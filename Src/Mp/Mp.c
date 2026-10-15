/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Pi/PiMultiPhase.h>      // EFI_AP_PROCEDURE, used by Protocol/MpService.h
#include <Protocol/MpService.h>

#include "Mp.h"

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
  return Mp->StartupThisAP (
                Mp,
                (EFI_AP_PROCEDURE)Proc,
                ProcessorNumber,
                NULL,
                TimeoutMicroseconds,
                Context,
                &Finished
                );
}
