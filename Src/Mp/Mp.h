/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_MP_H_
#define ZENOS_MP_H_

#include <Uefi.h>

//
// Public facade for the Mp group: multi-processor topology and (later) running
// code on a chosen core via EFI_MP_SERVICES_PROTOCOL. The BSP runs the control
// plane (OS + ZMP server); APs are the experiment plane.
//

//
// Upper bound on cores we enumerate. Ample for the target single-socket Zen
// parts; a larger machine is clamped to this many.
//
#define MP_MAX_CORES  64

/// Per-processor information (a snapshot from EFI_MP_SERVICES_PROTOCOL).
typedef struct {
  UINT64    ApicId;    ///< Local APIC ID (EFI_PROCESSOR_INFORMATION.ProcessorId).
  UINT32    Flags;     ///< StatusFlag: bit0 BSP, bit1 enabled, bit2 healthy.
  UINT32    Package;   ///< Physical package number.
  UINT32    Core;      ///< Physical core within package.
  UINT32    Thread;    ///< Logical thread within core.
} MP_CORE_INFO;

/// Snapshot of the machine's processor topology.
typedef struct {
  UINTN           Count;               ///< Processors enumerated (<= MP_MAX_CORES).
  UINTN           BspIndex;            ///< Processor number of the BSP.
  MP_CORE_INFO    Cores[MP_MAX_CORES];
} MP_TOPOLOGY;

/**
  Enumerate the processor topology via EFI_MP_SERVICES_PROTOCOL.

  @param[out]  Topo  Receives the topology snapshot.

  @retval EFI_SUCCESS            Topology filled in.
  @retval EFI_NOT_FOUND          EFI_MP_SERVICES_PROTOCOL is unavailable.
  @retval EFI_INVALID_PARAMETER  Topo is NULL.
  @retval other                  An MP services call failed.
**/
EFI_STATUS
MpGetTopology (
  OUT MP_TOPOLOGY  *Topo
  );

/// A function run on a specific processor by MpRunOnCore(). Same shape as the
/// UEFI EFI_AP_PROCEDURE, so callers need not pull in the PI headers.
typedef VOID (EFIAPI *MP_CORE_PROC)(
  IN VOID  *Context
  );

/**
  Run Proc(Context) on a specific processor and wait for it to finish.

  If ProcessorNumber is the current (bootstrap) processor, Proc runs inline on
  the caller. Otherwise it runs on that AP via EFI_MP_SERVICES_PROTOCOL in
  blocking mode, bounded by TimeoutMicroseconds so a wedged AP cannot hang the
  control plane (0 means wait forever).

  @param[in]  ProcessorNumber      Target processor (as indexed by MPINFO).
  @param[in]  Proc                 Function to run on that processor.
  @param[in]  Context              Opaque argument passed to Proc.
  @param[in]  TimeoutMicroseconds  AP run timeout, or 0 for no timeout.

  @retval EFI_SUCCESS            Proc ran to completion.
  @retval EFI_NOT_FOUND          MP services unavailable, or no such processor.
  @retval EFI_TIMEOUT            The AP did not finish within the timeout (it is now
                                 marked wedged, see MpMarkWedged).
  @retval EFI_NO_RESPONSE        The processor is marked wedged; nothing was run.
  @retval EFI_INVALID_PARAMETER  Proc is NULL, or the processor is the BSP/disabled.
  @retval other                  An MP services call failed.
**/
EFI_STATUS
MpRunOnCore (
  IN UINTN         ProcessorNumber,
  IN MP_CORE_PROC  Proc,
  IN VOID          *Context,
  IN UINTN         TimeoutMicroseconds
  );

/**
  Report the processor number of the current (bootstrap) processor.

  @param[out]  ProcessorNumber  Receives the caller's processor number.

  @retval EFI_SUCCESS            Filled in.
  @retval EFI_NOT_FOUND          MP services unavailable.
  @retval EFI_INVALID_PARAMETER  ProcessorNumber is NULL.
  @retval other                  An MP services call failed.
**/
EFI_STATUS
MpWhoAmI (
  OUT UINTN  *ProcessorNumber
  );

/**
  Send an NMI (via the local APIC ICR) to a specific processor.

  Used to unwedge an experiment AP that stopped returning: an NMI the AP can still
  take is delivered to the fault sandbox, which unwinds the run (see Fault.c). Sent
  from the BSP's local APIC to the target's APIC id; no-op effect if the target
  cannot take the NMI (the caller escalates).

  @param[in]  ProcessorNumber  Target processor (as indexed by MPINFO).

  @retval EFI_SUCCESS   The NMI was issued.
  @retval EFI_NOT_FOUND MP services unavailable.
  @retval other         The processor information could not be read.
**/
EFI_STATUS
MpSendNmi (
  IN UINTN  ProcessorNumber
  );

/**
  Start Proc(Context) on an AP without waiting for it to finish (non-blocking). The call
  returns as soon as the AP has been started, leaving it running independently of the
  control plane; this is how an interactive single-step session keeps a core suspended
  across control-plane round-trips. The target must be an AP (not the BSP).

  @param[in]   ProcessorNumber  Target processor (as indexed by MPINFO); must be an AP.
  @param[in]   Proc             Function to run on that processor.
  @param[in]   Context          Opaque argument passed to Proc.
  @param[out]  Finished         Caller-owned, persistent flag set TRUE by MP services when
                                Proc returns. Must outlive the AP (do not pass a stack var).
  @param[out]  WaitEvent        The MP wait event; the caller closes it after the AP is
                                finished (gBS->CloseEvent).

  @retval EFI_SUCCESS            The AP was started.
  @retval EFI_NOT_FOUND          MP services unavailable, or no such processor.
  @retval EFI_NO_RESPONSE        The processor is marked wedged; nothing was started.
  @retval EFI_INVALID_PARAMETER  Proc is NULL, or the processor is the BSP.
  @retval other                  CreateEvent or StartupThisAP failed.
**/
EFI_STATUS
MpStartApAsync (
  IN  UINTN            ProcessorNumber,
  IN  MP_CORE_PROC     Proc,
  IN  VOID             *Context,
  OUT volatile BOOLEAN *Finished,
  OUT EFI_EVENT        *WaitEvent
  );

/**
  Mark a processor as wedged: it stopped returning and could not be recovered, so
  only a reset frees it. Its SMT siblings (same package and core) are marked too: a
  wedge inside microcode stalls the whole physical core. From then on MpRunOnCore
  and MpStartApAsync refuse them with EFI_NO_RESPONSE without calling MP services
  (handing work to an AP that cannot run hangs MP services, and the BSP with it), and
  MPINFO reports them without the health bit. The mark lasts until reboot.

  @param[in]  ProcessorNumber  Processor to mark (as indexed by MPINFO).
**/
VOID
MpMarkWedged (
  IN UINTN  ProcessorNumber
  );

/**
  Report whether a processor was marked wedged (see MpMarkWedged).

  @param[in]  ProcessorNumber  Processor to check (as indexed by MPINFO).

  @retval TRUE   The processor is wedged; work dispatched to it is refused.
  @retval FALSE  The processor is not known to be wedged.
**/
BOOLEAN
MpIsWedged (
  IN UINTN  ProcessorNumber
  );

#endif // ZENOS_MP_H_
