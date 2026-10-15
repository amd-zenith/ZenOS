/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_UCODE_H_
#define ZENOS_UCODE_H_

#include <Uefi.h>

//
// Public facade for the Ucode group: apply an AMD microcode patch to a chosen
// core (an AP, in the experiment plane) under the fault sandbox.
//

/// Outcome of an UcodeApply() that actually ran on the target core.
typedef struct {
  UINT64     OldRev;     ///< Patch level before the load (RDMSR 0x8B).
  UINT64     NewRev;     ///< Patch level after the load.
  BOOLEAN    SandboxOk;  ///< The fault sandbox was active on the target core.
  BOOLEAN    Faulted;    ///< The load raised a CPU exception (then NewRev==OldRev).
  UINTN      Vector;     ///< Faulting vector when Faulted.
} UCODE_RESULT;

/**
  Apply an AMD microcode patch on a chosen core.

  Copies Patch into a page-aligned buffer, then on the target core (under the
  fault sandbox) writes the buffer address to MSR_AMD64_PATCH_LOADER and reads the
  patch level before and after. The CPU itself validates the patch (signature and
  CPU match); a non-matching or rejected patch leaves the level unchanged without
  faulting (Res->NewRev == Res->OldRev).

  @param[in]   Core   Target processor number (as indexed by MPINFO).
  @param[in]   Patch  The raw AMD patch blob (header + data).
  @param[in]   Len    Length of Patch in bytes.
  @param[out]  Res    Outcome; valid only when this returns EFI_SUCCESS.

  @retval EFI_SUCCESS            The op ran on the core; inspect Res.
  @retval EFI_BAD_BUFFER_SIZE    Len is implausible for a patch.
  @retval EFI_OUT_OF_RESOURCES   Could not allocate the patch buffer.
  @retval EFI_INVALID_PARAMETER  Patch or Res is NULL.
  @retval other                  The target core was unreachable (see MpRunOnCore).
**/
EFI_STATUS
UcodeApply (
  IN  UINTN         Core,
  IN  CONST UINT8   *Patch,
  IN  UINTN         Len,
  OUT UCODE_RESULT  *Res
  );

#endif // ZENOS_UCODE_H_
