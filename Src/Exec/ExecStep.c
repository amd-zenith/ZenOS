/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Exec.h"
#include "Fault/Fault.h"
#include "Mp/Mp.h"

//
// Interactive single-step: one code buffer run on an AP that stays suspended between the
// control plane's requests. The AP is launched once (non-blocking); its #DB handler pauses
// after each batch and spins on the shared session, which the BSP drives across ZMP
// requests. Stepping is always via RFLAGS.TF, so a session is interruptible between
// batches (a normal loop cannot run away). Because FaultProtect's recovery state is global
// and the session holds an AP, only one session can run at a time and the other
// FaultProtect-based operations are refused by the control plane while it is active.
//

STATIC FAULT_STEP_SESSION  mSession;       // shared with the AP's #DB handler
STATIC EXEC_CONTEXT        mCtx;           // exec-context for the stepped run
STATIC volatile BOOLEAN    mApFinished;    // set by MP services when the AP procedure returns
STATIC EFI_EVENT           mWaitEvent;
STATIC BOOLEAN             mActive = FALSE;

STATIC
VOID
StepProtected (
  IN VOID  *Ctx
  )
{
  ZenExecRun ((EXEC_CONTEXT *)Ctx);
}

//
// Runs on the AP for the whole session. Installs the sandbox, then runs the code under
// FaultProtect with interactive stepping armed; the handler pauses at each batch. When the
// run ends (the code returned, faulted, or was stopped) it records the final status.
//
STATIC
VOID
EFIAPI
StepApProc (
  IN VOID  *Arg
  )
{
  FAULT_INFO  Fault;
  BOOLEAN     Faulted;

  (VOID)Arg;

  if (EFI_ERROR (FaultInitCore ())) {
    mSession.Status = FAULT_STEP_STATUS_SANDBOX_FAIL;
    return;
  }

  ZeroMem (&Fault, sizeof (Fault));
  Faulted = (BOOLEAN)(FaultProtect (StepProtected, &mCtx, &Fault) == EFI_DEVICE_ERROR);

  if (mSession.Status == FAULT_STEP_STATUS_DONE_STOP) {
    // The handler already recorded the abort before unwinding; nothing more to do.
  } else if (Faulted) {
    CopyMem (&mSession.Regs, &Fault, sizeof (FAULT_INFO));
    mSession.Status = FAULT_STEP_STATUS_DONE_FAULT;
  } else {
    mSession.Ret    = mCtx.Ret;
    mSession.Status = FAULT_STEP_STATUS_DONE_RET;
  }
}

//
// Poll the session until it leaves the in-progress states (STARTING/RUNNING) for a pause
// or a terminal status, bounded by TimeoutUs (0 = forever).
//
STATIC
EFI_STATUS
StepWait (
  IN UINTN  TimeoutUs
  )
{
  UINTN  Waited;

  Waited = 0;
  while ((mSession.Status == FAULT_STEP_STATUS_STARTING) ||
         (mSession.Status == FAULT_STEP_STATUS_RUNNING))
  {
    if ((TimeoutUs != 0) && (Waited >= TimeoutUs)) {
      return EFI_TIMEOUT;
    }

    gBS->Stall (20);
    Waited += 20;
  }

  return EFI_SUCCESS;
}

BOOLEAN
ExecStepActive (
  VOID
  )
{
  return mActive;
}

CONST FAULT_STEP_SESSION *
ExecStepSession (
  VOID
  )
{
  return &mSession;
}

EFI_STATUS
ExecStepStart (
  IN UINT32  Core,
  IN UINT64  CodeAddr,
  IN UINT64  CodeLen,
  IN UINT64  OutAddr,
  IN UINT64  OutCap,
  IN UINTN   WaitTimeoutUs
  )
{
  EFI_STATUS  Status;

  if (mActive) {
    return EFI_ALREADY_STARTED;
  }

  ZeroMem (&mSession, sizeof (mSession));
  mSession.CodeLo = CodeAddr;
  mSession.CodeHi = CodeAddr + CodeLen;
  mSession.Status = FAULT_STEP_STATUS_STARTING;
  mSession.Cmd    = FAULT_STEP_CMD_NONE;
  mSession.Budget = 0;   // pause at the first instruction

  ZeroMem (&mCtx, sizeof (mCtx));
  mCtx.CodeAddr    = CodeAddr;
  mCtx.OutAddr     = OutAddr;
  mCtx.OutLen      = OutCap;
  mCtx.CoreId      = Core;
  mCtx.Flags       = EXEC_FLAG_STEP;
  mCtx.RoutineGate = (UINT64)(UINTN)ExecRoutineGate;

  //
  // Arm the handler before launching so the AP's first #DB (code entry) is handled as a
  // step. MpStartApAsync returns immediately, leaving the AP suspended at the first pause.
  //
  FaultInteractiveBegin (&mSession);

  mApFinished = FALSE;
  mWaitEvent  = NULL;
  Status      = MpStartApAsync (Core, StepApProc, NULL, &mApFinished, &mWaitEvent);
  if (EFI_ERROR (Status)) {
    FaultInteractiveEnd ();
    return Status;
  }

  mActive = TRUE;

  Status = StepWait (WaitTimeoutUs);
  if (EFI_ERROR (Status)) {
    //
    // The AP never reached the entry pause within the timeout. Try to stop and tear down
    // so we do not leave the session half-open.
    //
    ExecStepStop (WaitTimeoutUs);
    return Status;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
ExecStepOnce (
  IN UINT64  Budget,
  IN UINTN   WaitTimeoutUs
  )
{
  if (!mActive) {
    return EFI_NOT_STARTED;
  }

  if (mSession.Status != FAULT_STEP_STATUS_PAUSED) {
    return EFI_NOT_READY;   // only steppable from a pause (already finished otherwise)
  }

  if (Budget == 0) {
    Budget = 1;
  }

  //
  // Set the batch budget, mark RUNNING, then issue STEP. x86 store ordering makes Budget
  // and Status visible to the AP before it observes the command.
  //
  mSession.Budget = (INT64)Budget;
  mSession.Status = FAULT_STEP_STATUS_RUNNING;
  mSession.Cmd    = FAULT_STEP_CMD_STEP;

  return StepWait (WaitTimeoutUs);
}

EFI_STATUS
ExecStepStop (
  IN UINTN  WaitTimeoutUs
  )
{
  UINTN  Waited;

  if (!mActive) {
    return EFI_SUCCESS;
  }

  //
  // If the run has not already finished, ask it to abort. A paused AP sees this at once;
  // a running batch sees it at its next pause.
  //
  if ((mSession.Status != FAULT_STEP_STATUS_DONE_RET) &&
      (mSession.Status != FAULT_STEP_STATUS_DONE_FAULT) &&
      (mSession.Status != FAULT_STEP_STATUS_DONE_STOP) &&
      (mSession.Status != FAULT_STEP_STATUS_SANDBOX_FAIL))
  {
    mSession.Cmd = FAULT_STEP_CMD_STOP;
  }

  //
  // Wait for the AP procedure to actually return so the core and the wait event are free.
  //
  Waited = 0;
  while (!mApFinished) {
    if ((WaitTimeoutUs != 0) && (Waited >= WaitTimeoutUs)) {
      MpMarkWedged ((UINTN)mCtx.CoreId);
      return EFI_TIMEOUT;   // AP wedged (e.g. a hung instruction); recover by reset
    }

    gBS->Stall (20);
    Waited += 20;
  }

  if (mWaitEvent != NULL) {
    gBS->CloseEvent (mWaitEvent);
    mWaitEvent = NULL;
  }

  FaultInteractiveEnd ();
  mActive = FALSE;
  return EFI_SUCCESS;
}
