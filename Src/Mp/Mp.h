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
  @retval EFI_TIMEOUT            The AP did not finish within the timeout.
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

#endif // ZENOS_MP_H_
