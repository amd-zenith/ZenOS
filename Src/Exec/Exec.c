/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Exec.h"
#include "Console/Console.h"
#include "Fault/Fault.h"
#include "Mp/Mp.h"

//
// Watchdog cadence, the grace window allowed for an injected NMI to unwedge a hung
// core before we give up on it (rung 1 of the recovery ladder), and the longest we
// wait for MP services to retire a finished run (it polls its APs on its own timer)
// before handing the core more work.
//
#define EXEC_POLL_STEP_US   50
#define EXEC_NMI_GRACE_US   200000    // 200 ms
#define EXEC_IDLE_WAIT_US   1000000   // 1 s

//
// The trampoline (ExecTrampoline.nasm) addresses these fields by hard-coded byte
// offset. Keep the struct and the assembly in lock-step: if these fail, fix the
// offsets in ExecTrampoline.nasm to match.
//
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, CodeAddr) == 0, "trampoline expects CodeAddr at 0");
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, Ret) == 64, "trampoline expects Ret at 64");
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, Rdtsc) == 72, "trampoline expects Rdtsc at 72");
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, Flags) == 80, "trampoline expects Flags at 80");
STATIC_ASSERT (OFFSET_OF (EXEC_CONTEXT, RoutineGate) == 88, "uploaded code reads RoutineGate at 88");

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
  EXEC_CONTEXT        *Ctx;
  volatile BOOLEAN    Done;        // out: set by the target core as its last act (the run returned)
  BOOLEAN             SandboxOk;   // out: the sandbox is active on the target core
  BOOLEAN         Faulted;     // out: the code raised a CPU exception
  FAULT_INFO      Regs;        // out: captured CPU state when Faulted
  BOOLEAN         Hwbp;        // in:  load the debug registers below for the run
  UINT64          Dr[4];       // in:  DR0-DR3 breakpoint addresses
  UINT64          Dr7;         // in:  DR7 control
  UINT64          Dr6;         // out: DR6 status after the run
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
    MemoryFence ();
    Op->Done = TRUE;
    return; // do not jump into arbitrary code without a net to catch a fault
  }

  //
  // Load hardware breakpoints on THIS core (debug registers are per-logical-processor)
  // for the duration of the run. A triggered breakpoint raises #DB, caught by the
  // sandbox like any fault. Clear DR6 first so a stale status is not misread.
  //
  if (Op->Hwbp) {
    AsmWriteDr0 (Op->Dr[0]);
    AsmWriteDr1 (Op->Dr[1]);
    AsmWriteDr2 (Op->Dr[2]);
    AsmWriteDr3 (Op->Dr[3]);
    AsmWriteDr6 (0);
    AsmWriteDr7 (Op->Dr7);
  }

  Op->Faulted = (BOOLEAN)(FaultProtect (ExecProtected, Op->Ctx, &Fault) == EFI_DEVICE_ERROR);
  CopyMem (&Op->Regs, &Fault, sizeof (FAULT_INFO));

  //
  // Read which breakpoint fired, then disarm so the registers do not linger on this
  // core and trip later, unrelated code.
  //
  if (Op->Hwbp) {
    Op->Dr6 = AsmReadDr6 ();
    AsmWriteDr7 (0);
    AsmWriteDr6 (0);
  }

  //
  // Tell the watchdog the run is over. MP services also learns it, but only at its
  // own polling interval (tens of ms), which is too late to time short runs.
  //
  MemoryFence ();
  Op->Done = TRUE;
}

//
// One run slot per core. A slot holds everything the core's run touches: the op, a
// private copy of the caller's exec-context, and MP services' finished flag and wait
// event. Keeping them per core and file-static means a wedged AP only ever holds
// pointers into its own slot, which nothing reuses because a wedged core is refused
// work (MpMarkWedged); no later run on another core, and no BSP stack frame, can be
// overwritten if it ever resumes.
//
typedef struct {
  EXEC_CORE_OP        Op;
  EXEC_CONTEXT        Ctx;        // the copy of the caller's context the code runs with
  volatile BOOLEAN    Finished;   // set by MP services once it has seen the AP return
  EFI_EVENT           Event;      // MP services' wait event for the run
  BOOLEAN             Pending;    // started; MP services has not yet retired it
} EXEC_SLOT;

STATIC EXEC_SLOT  mSlots[MP_MAX_CORES];

//
// Poll Flag up to TimeoutUs (0 = forever). Returns TRUE once it is set, FALSE on
// timeout.
//
STATIC
BOOLEAN
ExecWaitFlag (
  IN volatile BOOLEAN  *Flag,
  IN UINTN             TimeoutUs
  )
{
  UINTN  Waited;

  Waited = 0;
  while (!*Flag) {
    if ((TimeoutUs != 0) && (Waited >= TimeoutUs)) {
      return FALSE;
    }

    gBS->Stall (EXEC_POLL_STEP_US);
    Waited += EXEC_POLL_STEP_US;
  }

  return TRUE;
}

//
// Free a slot's MP wait event once MP services has retired its run.
//
STATIC
VOID
ExecRetire (
  IN EXEC_SLOT  *Slot
  )
{
  if (Slot->Event != NULL) {
    gBS->CloseEvent (Slot->Event);
    Slot->Event = NULL;
  }

  Slot->Pending = FALSE;
}

EFI_STATUS
ExecRunOnCore (
  IN     UINT32        Core,
  IN OUT EXEC_CONTEXT  *Ctx,
  IN OUT EXEC_STEP     *Step       OPTIONAL,
  IN OUT EXEC_HWBP     *Hwbp       OPTIONAL,
  IN     UINTN         TimeoutUs,
  OUT    EXEC_RESULT   *Result
  )
{
  EXEC_SLOT     *Slot;
  EXEC_CORE_OP  *Op;
  EFI_STATUS    Status;
  UINTN         Me;
  BOOLEAN       Wedged;

  ZeroMem (Result, sizeof (*Result));

  if (Core >= MP_MAX_CORES) {
    return EFI_NOT_FOUND;
  }

  if (MpIsWedged (Core)) {
    return EFI_NO_RESPONSE;
  }

  Status = MpWhoAmI (&Me);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // The core's previous run returned (it set Done), but MP services may not have
  // noticed yet; it rejects new work for an AP it still thinks is busy.
  //
  Slot = &mSlots[Core];
  if (Slot->Pending) {
    if (!ExecWaitFlag (&Slot->Finished, EXEC_IDLE_WAIT_US)) {
      return EFI_NOT_READY;
    }

    ExecRetire (Slot);
  }

  Op = &Slot->Op;
  ZeroMem (Op, sizeof (*Op));
  CopyMem (&Slot->Ctx, Ctx, sizeof (EXEC_CONTEXT));
  Op->Ctx = &Slot->Ctx;

  //
  // Expose the routine gate so the code can call device routines by id (see Exec.h).
  //
  Slot->Ctx.RoutineGate = (UINT64)(UINTN)ExecRoutineGate;

  if (Hwbp != NULL) {
    Op->Hwbp  = TRUE;
    Op->Dr[0] = Hwbp->Dr[0];
    Op->Dr[1] = Hwbp->Dr[1];
    Op->Dr[2] = Hwbp->Dr[2];
    Op->Dr[3] = Hwbp->Dr[3];
    Op->Dr7   = Hwbp->Dr7;
  }

  //
  // Trace single-step: tell the trampoline to set RFLAGS.TF (EXEC_FLAG_STEP) and arm
  // the fault module's tracer for the code range. FaultStepBeginTrace sets shared
  // state consumed by the handler on the target core; runs are serialized, so there
  // is no concurrent run.
  //
  if (Step != NULL) {
    Slot->Ctx.Flags |= EXEC_FLAG_STEP;
    FaultStepBeginTrace (Step->CodeLo, Step->CodeHi, Step->TraceBuf, Step->TraceLen);
  }

  Wedged = FALSE;

  if (Core == (UINT32)Me) {
    //
    // BSP target: you cannot watchdog yourself, so run inline (blocking). Running
    // experiments on the BSP risks the control plane; the host is expected to target
    // an AP, but keep the capability for parity with the old behavior.
    //
    ExecCoreProc (Op);
  } else {
    Slot->Finished = FALSE;
    Slot->Event    = NULL;
    Status         = MpStartApAsync (Core, ExecCoreProc, Op, &Slot->Finished, &Slot->Event);
    if (EFI_ERROR (Status)) {
      if (Step != NULL) {
        FaultStepEndTrace ();   // disarm the tracer we armed above
      }

      return Status;
    }

    Slot->Pending = TRUE;

    //
    // Watchdog the run on the core's own Done flag. On a missed deadline the core is
    // wedged; climb the recovery ladder -- rung 1: an injected NMI that the fault
    // sandbox unwinds in place.
    //
    if (!ExecWaitFlag (&Op->Done, TimeoutUs)) {
      Wedged = TRUE;
      ConsolePrint (L"EXEC:   core %u wedged (>%u us); NMI unwedge\n", Core, (UINT32)TimeoutUs);
      MpSendNmi (Core);

      if (ExecWaitFlag (&Op->Done, EXEC_NMI_GRACE_US)) {
        Result->Recovery = EXEC_RECOVERY_NMI;
        ConsolePrint (L"EXEC:   core %u recovered by NMI\n", Core);
      } else {
        Result->Recovery = EXEC_RECOVERY_NONE;
        ConsolePrint (L"EXEC:   core %u still wedged after NMI (reset needed)\n", Core);
      }
    }
  }

  //
  // Finalize the step tracer / hardware-breakpoint status. (Meaningful only when the
  // core actually returned; on an unrecovered wedge they are best-effort.)
  //
  if (Step != NULL) {
    Step->Records = FaultStepEndTrace ();
  }

  if (Hwbp != NULL) {
    Hwbp->Dr6 = Op->Dr6;
  }

  if (!Op->Done) {
    //
    // Never came back, even after recovery attempts: the core is truly wedged. Refuse
    // it from now on, and leave its slot (and MP wait event) alone: the AP still
    // references them. It got far enough to run, so the sandbox was up.
    //
    MpMarkWedged (Core);
    Result->Outcome   = ExecOutcomeTimedOut;
    Result->SandboxOk = TRUE;
    Result->Recovery  = EXEC_RECOVERY_NONE;
    return EFI_SUCCESS;
  }

  if (Slot->Pending && Slot->Finished) {
    ExecRetire (Slot);
  }

  CopyMem (Ctx, &Slot->Ctx, sizeof (EXEC_CONTEXT));   // Ret / Rdtsc back to the caller
  Result->SandboxOk = Op->SandboxOk;

  if (Wedged) {
    //
    // It only came back because we intervened: a (recovered) timeout, not a real
    // result. Result->Recovery was set above.
    //
    Result->Outcome = ExecOutcomeTimedOut;
    return EFI_SUCCESS;
  }

  if (Op->Faulted) {
    Result->Outcome = ExecOutcomeFaulted;
    CopyMem (&Result->Regs, &Op->Regs, sizeof (FAULT_INFO));
  } else {
    Result->Outcome = ExecOutcomeCompleted;
  }

  return EFI_SUCCESS;
}
