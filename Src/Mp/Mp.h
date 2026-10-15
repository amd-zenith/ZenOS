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

#endif // ZENOS_MP_H_
