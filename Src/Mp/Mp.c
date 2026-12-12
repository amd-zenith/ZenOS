/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/LocalApicLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Pi/PiMultiPhase.h>      // EFI_AP_PROCEDURE, used by Protocol/MpService.h
#include <Protocol/MpService.h>
#include <Register/Intel/LocalApic.h>

#include "Mp.h"

//
// Processors that stopped returning and could not be recovered (see MpMarkWedged).
//
STATIC BOOLEAN  mWedged[MP_MAX_CORES];

//
// Write the local APIC Interrupt Command Register to send an IPI from the current
// (bootstrap) processor to ApicId. Mirrors the mechanics of BaseXApicX2ApicLib's
// internal SendIpi (whose public wrappers do not cover NMI): x2APIC is a single MSR
// write; xAPIC is a two-dword MMIO write gated on the delivery-status bit.
//
STATIC
VOID
MpApicSendIpi (
  IN UINT32  IcrLow,
  IN UINT32  ApicId
  )
{
  UINTN               Base;
  BOOLEAN             IntState;
  LOCAL_APIC_ICR_LOW  Reg;

  if (GetApicMode () == LOCAL_APIC_MODE_XAPIC) {
    IntState = SaveAndDisableInterrupts ();
    Base     = GetLocalApicBaseAddress ();

    do {
      Reg.Uint32 = MmioRead32 (Base + XAPIC_ICR_LOW_OFFSET);
    } while (Reg.Bits.DeliveryStatus != 0);

    MmioWrite32 (Base + XAPIC_ICR_HIGH_OFFSET, ApicId << 24);
    MmioWrite32 (Base + XAPIC_ICR_LOW_OFFSET, IcrLow); // the low write dispatches the IPI

    do {
      Reg.Uint32 = MmioRead32 (Base + XAPIC_ICR_LOW_OFFSET);
    } while (Reg.Bits.DeliveryStatus != 0);

    SetInterruptState (IntState);
  } else {
    AsmWriteMsr64 (X2APIC_MSR_ICR_ADDRESS, LShiftU64 ((UINT64)ApicId, 32) | IcrLow);
  }
}

EFI_STATUS
MpGetTopology (
  OUT MP_TOPOLOGY  *Topo
  )
{
  EFI_STATUS                 Status;
  EFI_MP_SERVICES_PROTOCOL   *Mp;
  UINTN                      Total;
  UINTN                      Enabled;
  UINTN                      Bsp;
  UINTN                      Index;
  EFI_PROCESSOR_INFORMATION  Info;

  if (Topo == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Topo, sizeof (*Topo));

  Status = gBS->LocateProtocol (&gEfiMpServiceProtocolGuid, NULL, (VOID **)&Mp);
  if (EFI_ERROR (Status)) {
    return EFI_NOT_FOUND;
  }

  Status = Mp->GetNumberOfProcessors (Mp, &Total, &Enabled);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Mp->WhoAmI (Mp, &Bsp);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Total > MP_MAX_CORES) {
    Total = MP_MAX_CORES;
  }

  Topo->Count    = Total;
  Topo->BspIndex = Bsp;

  for (Index = 0; Index < Total; Index++) {
    Status = Mp->GetProcessorInfo (Mp, Index, &Info);
    if (EFI_ERROR (Status)) {
      continue; // leave this slot zeroed
    }

    Topo->Cores[Index].ApicId  = Info.ProcessorId;
    Topo->Cores[Index].Flags   = Info.StatusFlag;
    if (mWedged[Index]) {
      Topo->Cores[Index].Flags &= ~(UINT32)PROCESSOR_HEALTH_STATUS_BIT;
    }

    Topo->Cores[Index].Package = Info.Location.Package;
    Topo->Cores[Index].Core    = Info.Location.Core;
    Topo->Cores[Index].Thread  = Info.Location.Thread;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
MpRunOnCore (
  IN UINTN         ProcessorNumber,
  IN MP_CORE_PROC  Proc,
  IN VOID          *Context,
  IN UINTN         TimeoutMicroseconds
  )
{
  EFI_STATUS                Status;
  EFI_MP_SERVICES_PROTOCOL  *Mp;
  UINTN                     Me;
  BOOLEAN                   Finished;

  if (Proc == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (MpIsWedged (ProcessorNumber)) {
    return EFI_NO_RESPONSE;
  }

  Status = gBS->LocateProtocol (&gEfiMpServiceProtocolGuid, NULL, (VOID **)&Mp);
  if (EFI_ERROR (Status)) {
    return EFI_NOT_FOUND;
  }

  Status = Mp->WhoAmI (Mp, &Me);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (ProcessorNumber == Me) {
    //
    // The target is the current (bootstrap) processor. StartupThisAP rejects the
    // BSP, so just run the function inline.
    //
    Proc (Context);
    return EFI_SUCCESS;
  }

  //
  // Blocking run on the AP (WaitEvent == NULL), bounded by the timeout so a
  // wedged experiment core cannot hang the control plane.
  //
  Finished = FALSE;
  Status   = Mp->StartupThisAP (
                   Mp,
                   (EFI_AP_PROCEDURE)Proc,
                   ProcessorNumber,
                   NULL,
                   TimeoutMicroseconds,
                   Context,
                   &Finished
                   );
  if (Status == EFI_TIMEOUT) {
    MpMarkWedged (ProcessorNumber);
  }

  return Status;
}

EFI_STATUS
MpStartApAsync (
  IN  UINTN             ProcessorNumber,
  IN  MP_CORE_PROC      Proc,
  IN  VOID              *Context,
  OUT volatile BOOLEAN  *Finished,
  OUT EFI_EVENT         *WaitEvent
  )
{
  EFI_STATUS                Status;
  EFI_MP_SERVICES_PROTOCOL  *Mp;
  UINTN                     Me;
  EFI_EVENT                 Event;

  if ((Proc == NULL) || (Finished == NULL) || (WaitEvent == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (MpIsWedged (ProcessorNumber)) {
    return EFI_NO_RESPONSE;
  }

  Status = gBS->LocateProtocol (&gEfiMpServiceProtocolGuid, NULL, (VOID **)&Mp);
  if (EFI_ERROR (Status)) {
    return EFI_NOT_FOUND;
  }

  Status = Mp->WhoAmI (Mp, &Me);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (ProcessorNumber == Me) {
    return EFI_INVALID_PARAMETER;   // the BSP cannot run a detached AP procedure
  }

  //
  // A non-blocking StartupThisAP needs a wait event; we poll *Finished and the session
  // state instead of waiting on it, and the caller closes the event when done. Timeout 0
  // (run forever) lets the AP stay suspended for the whole interactive session.
  //
  Status = gBS->CreateEvent (0, TPL_NOTIFY, NULL, NULL, &Event);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Finished = FALSE;
  Status    = Mp->StartupThisAP (
                    Mp,
                    (EFI_AP_PROCEDURE)Proc,
                    ProcessorNumber,
                    Event,
                    0,
                    Context,
                    (BOOLEAN *)Finished
                    );
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (Event);
    return Status;
  }

  *WaitEvent = Event;
  return EFI_SUCCESS;
}

EFI_STATUS
MpWhoAmI (
  OUT UINTN  *ProcessorNumber
  )
{
  EFI_STATUS                Status;
  EFI_MP_SERVICES_PROTOCOL  *Mp;

  if (ProcessorNumber == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = gBS->LocateProtocol (&gEfiMpServiceProtocolGuid, NULL, (VOID **)&Mp);
  if (EFI_ERROR (Status)) {
    return EFI_NOT_FOUND;
  }

  return Mp->WhoAmI (Mp, ProcessorNumber);
}

EFI_STATUS
MpSendNmi (
  IN UINTN  ProcessorNumber
  )
{
  EFI_STATUS                 Status;
  EFI_MP_SERVICES_PROTOCOL   *Mp;
  EFI_PROCESSOR_INFORMATION  Info;
  LOCAL_APIC_ICR_LOW         IcrLow;

  Status = gBS->LocateProtocol (&gEfiMpServiceProtocolGuid, NULL, (VOID **)&Mp);
  if (EFI_ERROR (Status)) {
    return EFI_NOT_FOUND;
  }

  Status = Mp->GetProcessorInfo (Mp, ProcessorNumber, &Info);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Physical-destination, edge-triggered, asserted NMI to the target's APIC id.
  //
  IcrLow.Uint32            = 0;
  IcrLow.Bits.DeliveryMode = LOCAL_APIC_DELIVERY_MODE_NMI;
  IcrLow.Bits.Level        = 1;
  MpApicSendIpi (IcrLow.Uint32, (UINT32)Info.ProcessorId);

  return EFI_SUCCESS;
}

VOID
MpMarkWedged (
  IN UINTN  ProcessorNumber
  )
{
  MP_TOPOLOGY  Topo;
  UINTN        Index;

  if (ProcessorNumber >= MP_MAX_CORES) {
    return;
  }

  mWedged[ProcessorNumber] = TRUE;

  //
  // A wedge inside microcode stalls the whole physical core, so its SMT siblings
  // cannot run either; and MP services hangs (taking the BSP with it) when it hands
  // work to an AP that never wakes. Refuse the siblings too.
  //
  if (EFI_ERROR (MpGetTopology (&Topo)) || (ProcessorNumber >= Topo.Count)) {
    return;
  }

  for (Index = 0; Index < Topo.Count; Index++) {
    if ((Topo.Cores[Index].Package == Topo.Cores[ProcessorNumber].Package) &&
        (Topo.Cores[Index].Core == Topo.Cores[ProcessorNumber].Core))
    {
      mWedged[Index] = TRUE;
    }
  }
}

BOOLEAN
MpIsWedged (
  IN UINTN  ProcessorNumber
  )
{
  return (BOOLEAN)((ProcessorNumber < MP_MAX_CORES) && mWedged[ProcessorNumber]);
}
