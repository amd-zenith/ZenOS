/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_FAULT_H_
#define ZENOS_FAULT_H_

#include <Uefi.h>

//
// Public facade for the Fault group: a CPU-exception recovery sandbox. Code run
// under FaultProtect() that triggers a CPU exception is caught and unwound back
// to the caller instead of resetting the machine -- the foundation for running
// arbitrary machine code and experimental microcode safely.
//

/// Captured CPU state from an exception. All fields are u64 and packed (no
/// padding), so the whole struct serializes directly onto the wire for GETREGS;
/// keep this field order in sync with the host client's register block.
typedef struct {
  UINT64    Captured;   // 1 if these registers came from a fault, else 0
  UINT64    Vector;     // exception vector (EFI_EXCEPTION_TYPE)
  UINT64    ErrorCode;  // exception error code, if the vector pushes one
  UINT64    Rip;        // faulting instruction pointer
  UINT64    Rflags;
  UINT64    Rax;
  UINT64    Rbx;
  UINT64    Rcx;
  UINT64    Rdx;
  UINT64    Rsi;
  UINT64    Rdi;
  UINT64    Rbp;
  UINT64    Rsp;        // stack pointer at fault
  UINT64    R8;
  UINT64    R9;
  UINT64    R10;
  UINT64    R11;
  UINT64    R12;
  UINT64    R13;
  UINT64    R14;
  UINT64    R15;
  UINT64    Cr0;
  UINT64    Cr2;        // faulting address for #PF
  UINT64    Cr3;
  UINT64    Cr4;
  UINT64    Cs;
  UINT64    Ss;
} FAULT_INFO;

/// A function that can be run inside the fault sandbox.
typedef VOID (*FAULT_PROTECTED_FN)(
  IN VOID  *Context
  );

/**
  Install CPU-exception handlers (via EFI_CPU_ARCH_PROTOCOL). Call once at startup.

  @retval EFI_SUCCESS    Handlers installed.
  @retval EFI_NOT_FOUND  The CPU architectural protocol is unavailable.
  @retval other          A handler could not be registered.
**/
EFI_STATUS
FaultInit (
  VOID
  );

/**
  Install the exception sandbox on the CURRENT core's IDT.

  Each logical processor has its own IDT, so code run on an AP (e.g. via
  MpRunOnCore) must install the sandbox on that core before FaultProtect() can
  catch its exceptions. FaultInit() already does this for the BSP (and registers
  the handlers, which is global); call FaultInitCore() from the AP. Idempotent.

  @retval EFI_SUCCESS  The sandbox is active on this core.
  @retval other        Installing the exception handlers failed.
**/
EFI_STATUS
FaultInitCore (
  VOID
  );

/**
  Run Func(Context) under fault protection.

  @param[in]   Func     The function to run.
  @param[in]   Context  Opaque argument passed to Func.
  @param[out]  Info     On a fault, the captured exception state (may be NULL).

  @retval EFI_SUCCESS       Func returned without faulting.
  @retval EFI_DEVICE_ERROR  Func raised a CPU exception; Info holds the details
                            and execution was unwound back here.
**/
EFI_STATUS
FaultProtect (
  IN  FAULT_PROTECTED_FN  Func,
  IN  VOID                *Context,
  OUT FAULT_INFO          *Info
  );

/**
  Copy the most recent captured fault state (from the last FaultProtect run that
  faulted). Captured is 0 if no fault has been captured since the last run started.
**/
VOID
FaultGetLast (
  OUT FAULT_INFO  *Info
  );

/**
  Self-test: deliberately raise a CPU exception inside the sandbox and confirm it
  is caught. Expected result is EFI_DEVICE_ERROR with Info describing a #GP.

  @param[out]  Info  The captured exception state (may be NULL).

  @retval EFI_DEVICE_ERROR  The test faulted and was recovered (success).
  @retval EFI_SUCCESS       The test did NOT fault (unexpected).
**/
EFI_STATUS
FaultSelfTest (
  OUT FAULT_INFO  *Info
  );

/**
  Single-step self-test: arm RFLAGS.TF over a short instruction sled and confirm the
  #DB handler can count each trap and RESUME the stepped code (handler return ->
  iretq), stopping cleanly at a fixed step limit. This proves the resume path (the
  foundation for single-step and breakpoints) works on this machine, as opposed to
  the fault sandbox's LongJump-out path.

  @param[out]  Steps      Number of single-step #DB traps counted (may be NULL).
  @param[out]  Completed  TRUE if the stepped sled ran to completion (may be NULL).

  @retval EFI_SUCCESS       Stepping ran and resumed to completion.
  @retval EFI_DEVICE_ERROR  A real CPU exception interrupted the test (caught).
**/
EFI_STATUS
FaultStepSelfTest (
  OUT UINTN    *Steps      OPTIONAL,
  OUT BOOLEAN  *Completed  OPTIONAL
  );

//
// A trace buffer written by FaultStepBeginTrace/FaultStepEndTrace holds an 8-byte
// header followed by fixed-size records: [u32 count][u32 record_size][records...].
// Each record is 18 UINT64 in this order: Rip, Rflags, Rax, Rbx, Rcx, Rdx, Rsi, Rdi,
// Rbp, Rsp, R8, R9, R10, R11, R12, R13, R14, R15. Kept in sync with the host parser.
//
#define FAULT_TRACE_HEADER_SIZE  8
#define FAULT_TRACE_RECORD_SIZE  (18 * sizeof (UINT64))

/**
  Arm trace single-stepping of code in [CodeLo, CodeHi). Each single-step (#DB) whose
  RIP falls in that range appends a register record to Buffer (after an 8-byte header);
  stepping stops when RIP leaves the range or Buffer fills. Call before running the
  code under FaultProtect; the run's trampoline sets RFLAGS.TF to begin.

  @param[in]  CodeLo   Start of the code range (inclusive).
  @param[in]  CodeHi   End of the code range (exclusive).
  @param[in]  Buffer   Trace buffer (may be NULL to disable recording).
  @param[in]  BufLen   Trace buffer size in bytes.
**/
VOID
FaultStepBeginTrace (
  IN UINT64  CodeLo,
  IN UINT64  CodeHi,
  IN UINT8   *Buffer,
  IN UINTN   BufLen
  );

/**
  Disarm trace single-stepping and finalize the trace buffer (writes the header).

  @return  The number of records captured.
**/
UINTN
FaultStepEndTrace (
  VOID
  );

//
// Interactive single-step session (step 8). Shared memory between the BSP (control
// plane) and the AP that runs the stepped code: the BSP issues Cmd (with Budget for a
// STEP) and reads Status/Regs/Steps/Ret; the AP's #DB handler drives Status and captures
// Regs at each pause. Stepping is always via RFLAGS.TF (one #DB per instruction), so a
// session is interruptible between batches. All volatile fields are polled across cores,
// which relies on x86 store ordering plus the volatile qualifier.
//
typedef struct {
  volatile UINT32    Cmd;      // BSP -> AP: FAULT_STEP_CMD_*
  volatile INT64     Budget;   // instructions to run on the next STEP (set before Cmd)
  volatile UINT32    Status;   // AP -> BSP: FAULT_STEP_STATUS_*
  volatile UINT64    Steps;    // total instructions stepped
  UINT64             CodeLo;   // stepping applies while RIP is in [CodeLo, CodeHi)
  UINT64             CodeHi;
  UINT64             Ret;      // code return value (filled by the Exec layer on DONE_RET)
  FAULT_INFO         Regs;     // registers at the current pause (or at a fault)
} FAULT_STEP_SESSION;

#define FAULT_STEP_CMD_NONE  0
#define FAULT_STEP_CMD_STEP  1   // run Budget instructions, then pause
#define FAULT_STEP_CMD_STOP  2   // abort the session (unwind out)

#define FAULT_STEP_STATUS_STARTING      0   // launched, not yet paused at entry
#define FAULT_STEP_STATUS_RUNNING       1   // executing a batch
#define FAULT_STEP_STATUS_PAUSED        2   // paused, Regs valid, awaiting a command
#define FAULT_STEP_STATUS_DONE_RET      3   // the code returned (Ret valid)
#define FAULT_STEP_STATUS_DONE_FAULT    4   // the code faulted (Regs = fault state)
#define FAULT_STEP_STATUS_DONE_STOP     5   // aborted by STOP
#define FAULT_STEP_STATUS_SANDBOX_FAIL  6   // the fault sandbox did not come up

/**
  Arm interactive single-stepping with the given session. Call on the core that will run
  the code, before the stepped run; the run's trampoline sets RFLAGS.TF to begin, and the
  handler drives the session. FaultInteractiveEnd disarms it.
**/
VOID
FaultInteractiveBegin (
  IN FAULT_STEP_SESSION  *Session
  );

VOID
FaultInteractiveEnd (
  VOID
  );

/**
  Short ASCII mnemonic for an exception vector, e.g. "#GP".
**/
CONST CHAR8 *
FaultName (
  IN UINTN  Vector
  );

#endif // ZENOS_FAULT_H_
