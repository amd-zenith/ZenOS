/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>

#include "Exec.h"
#include "Fault/Fault.h"
#include "Mp/Mp.h"

//
// The trampoline (ExecTrampoline.nasm) addresses these fields by hard-coded byte
// offset. Keep the struct and the assembly in lock-step: if these fail, fix the
// offsets in ExecTrampoline.nasm to match.
//
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, CodeAddr) == 0, "trampoline expects CodeAddr at 0");
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, Ret) == 64, "trampoline expects Ret at 64");
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, Rdtsc) == 72, "trampoline expects Rdtsc at 72");

//
// FaultProtect runs this with the EXEC_CONTEXT as its opaque argument. Keeping the
// trampoline call behind a tiny C shim keeps the FAULT_PROTECTED_FN signature.
//
STATIC
VOID
ExecProtected (
  IN VOID  *Context
  )
{
  ZenExecRun ((EXEC_CONTEXT *)Context);
}

//
// Everything an exec run needs on the target core, shared across the MP boundary.
//
typedef struct {
  EXEC_CONTEXT    *Ctx;
  BOOLEAN         SandboxOk;   // out: the sandbox is active on the target core
  BOOLEAN         Faulted;     // out: the code raised a CPU exception
  FAULT_INFO      Regs;        // out: captured CPU state when Faulted
} EXEC_CORE_OP;

//
// Runs on the target core (inline on the BSP, or on an AP via StartupThisAP).
// Installs the fault sandbox on this core first -- each core has its own IDT --
// then calls the code under FaultProtect so a crash is contained here.
//
STATIC
VOID
EFIAPI
ExecCoreProc (
  IN VOID  *Context
  )
{
  EXEC_CORE_OP  *Op = (EXEC_CORE_OP *)Context;
  FAULT_INFO    Fault;

  ZeroMem (&Fault, sizeof (Fault));

  Op->SandboxOk = (BOOLEAN)(!EFI_ERROR (FaultInitCore ()));
  if (!Op->SandboxOk) {
    return; // do not jump into arbitrary code without a net to catch a fault
  }

  Op->Faulted = (BOOLEAN)(FaultProtect (ExecProtected, Op->Ctx, &Fault) == EFI_DEVICE_ERROR);
  CopyMem (&Op->Regs, &Fault, sizeof (FAULT_INFO));
}

EFI_STATUS
ExecRunOnCore (
  IN     UINT32        Core,
  IN OUT EXEC_CONTEXT  *Ctx,
  IN     UINTN         TimeoutUs,
  OUT    BOOLEAN       *SandboxOk,
  OUT    BOOLEAN       *Faulted,
  OUT    FAULT_INFO    *Regs
  )
{
  EXEC_CORE_OP  Op;
  EFI_STATUS    Status;

  ZeroMem (&Op, sizeof (Op));
  Op.Ctx = Ctx;

  Status = MpRunOnCore (Core, ExecCoreProc, &Op, TimeoutUs);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *SandboxOk = Op.SandboxOk;
  *Faulted   = Op.Faulted;
  if (Regs != NULL) {
    CopyMem (Regs, &Op.Regs, sizeof (FAULT_INFO));
  }

  return EFI_SUCCESS;
}
