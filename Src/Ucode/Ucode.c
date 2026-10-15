/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>

#include "Ucode.h"
#include "Fault/Fault.h"
#include "Mp/Mp.h"

#define MSR_AMD64_PATCH_LEVEL   0x0000008B  // RDMSR: current microcode patch level
#define MSR_AMD64_PATCH_LOADER  0xC0010020  // WRMSR: physical address of patch to load

#define UCODE_MIN_LEN           64          // smaller than any real patch header
#define UCODE_MAX_LEN           (64 * 1024) // sanity bound
#define UCODE_APPLY_TIMEOUT_US  2000000     // 2s; a wedged AP cannot hang the BSP

//
// Shared between the BSP (which allocates and copies the patch) and the target
// core (which performs the load).
//
typedef struct {
  UINT64     PatchAddr;
  UINT64     OldRev;
  UINT64     NewRev;
  BOOLEAN    SandboxOk;
  BOOLEAN    Faulted;
  UINTN      Vector;
} UCODE_OP;

//
// Runs under FaultProtect(): a bad blob or address raises a CPU exception, which
// the sandbox catches instead of wedging the core.
//
STATIC
VOID
LoadPatchProtected (
  IN VOID  *Context
  )
{
  UCODE_OP  *Op = (UCODE_OP *)Context;

  AsmWriteMsr64 (MSR_AMD64_PATCH_LOADER, Op->PatchAddr);
}

//
// Runs on the target core (inline on the BSP, or on an AP via StartupThisAP).
//
STATIC
VOID
EFIAPI
UcodeApplyProc (
  IN VOID  *Context
  )
{
  UCODE_OP    *Op = (UCODE_OP *)Context;
  FAULT_INFO  Fault;

  Op->SandboxOk = (BOOLEAN)(!EFI_ERROR (FaultInitCore ()));
  if (!Op->SandboxOk) {
    return;
  }

  Op->OldRev  = AsmReadMsr64 (MSR_AMD64_PATCH_LEVEL);
  Op->Faulted = (BOOLEAN)(FaultProtect (LoadPatchProtected, Op, &Fault) == EFI_DEVICE_ERROR);
  Op->NewRev  = AsmReadMsr64 (MSR_AMD64_PATCH_LEVEL);
  Op->Vector  = Fault.Vector;
}

EFI_STATUS
UcodeApply (
  IN  UINTN         Core,
  IN  CONST UINT8   *Patch,
  IN  UINTN         Len,
  OUT UCODE_RESULT  *Res
  )
{
  EFI_STATUS  Status;
  UCODE_OP    Op;
  VOID        *Buf;
  UINTN       Pages;

  if ((Res == NULL) || (Patch == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Len < UCODE_MIN_LEN) || (Len > UCODE_MAX_LEN)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  //
  // The AMD patch loader takes a physical address and requires alignment; a
  // page-aligned allocation satisfies it (UEFI identity-maps, so VA == PA). The
  // load is synchronous, so the buffer is only needed until MpRunOnCore returns.
  //
  Pages = EFI_SIZE_TO_PAGES (Len);
  Buf   = AllocatePages (Pages);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (Buf, Patch, Len);

  ZeroMem (&Op, sizeof (Op));
  Op.PatchAddr = (UINT64)(UINTN)Buf;

  Status = MpRunOnCore (Core, UcodeApplyProc, &Op, UCODE_APPLY_TIMEOUT_US);

  FreePages (Buf, Pages);

  if (EFI_ERROR (Status)) {
    return Status; // core unreachable / timeout
  }

  Res->OldRev    = Op.OldRev;
  Res->NewRev    = Op.NewRev;
  Res->SandboxOk = Op.SandboxOk;
  Res->Faulted   = Op.Faulted;
  Res->Vector    = Op.Vector;
  return EFI_SUCCESS;
}
