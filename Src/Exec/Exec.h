/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_EXEC_H_
#define ZENOS_EXEC_H_

#include <Uefi.h>

#include "Fault/Fault.h"

//
// Public facade for the Exec group: run host-uploaded machine code on a chosen
// core, under the fault sandbox. The code is reached through an assembly
// trampoline (ExecTrampoline.nasm) that saves every register, hands the code a
// pointer to its EXEC_CONTEXT, calls it, and captures the return value and the
// elapsed timestamp counter. A CPU exception inside the code is caught by the
// per-core sandbox and reported with the full register state instead of hanging.
//

//
// Context handed to the uploaded code. On entry the code receives a pointer to
// this structure in RAX (the uploaded-code convention). It is deliberately a flat
// array of UINT64 so its layout is stable and matches the fixed offsets hard-coded
// in ExecTrampoline.nasm; Exec.c static-asserts the offsets the trampoline uses.
// Extend it only by appending fields (never reordering) to stay compatible.
//
typedef struct {
  UINT64    CodeAddr;      // in:  address of the code to call
  UINT64    InAddr;        // in:  input buffer address (0 if none)
  UINT64    InLen;         // in:  input buffer length
  UINT64    OutAddr;       // in:  output buffer address (0 if none)
  UINT64    OutLen;        // in:  output buffer capacity
  UINT64    ScratchAddr;   // in:  scratch buffer address (0 if none)
  UINT64    ScratchLen;    // in:  scratch buffer length
  UINT64    CoreId;        // in:  processor number the code runs on
  UINT64    Ret;           // out: the code's return value (RAX after it returns)
  UINT64    Rdtsc;         // out: elapsed TSC ticks across the call
  UINT64    Flags;         // in:  EXEC_FLAG_* (read by the trampoline)
  UINT64    RoutineGate;   // in:  address of the routine gate (see EXEC_ROUTINE below)
} EXEC_CONTEXT;

//
// EXEC_CONTEXT.Flags bits (read by ZenExecRun in ExecTrampoline.nasm).
//
#define EXEC_FLAG_STEP  0x1   // arm RFLAGS.TF so the code is single-stepped

//
// Routine gate: device routines the uploaded code can call back into by id while it
// runs, to use device capabilities it cannot perform itself (timestamp, read/write an
// MSR, ...). The code reads the gate address from EXEC_CONTEXT.RoutineGate and calls
// it with:
//   RAX = routine id, RCX = EXEC_CONTEXT*, RDX = arg1, R8 = arg2;  result in RAX.
// An unknown id returns 0. The gate follows the MS x64 convention otherwise (callee
// preserves RBX, RBP, RDI, RSI, RSP, R12-R15), with the id carried in RAX so the two
// argument registers map straight through to the handler. A routine runs inside the
// run's fault sandbox, so a routine that faults (e.g. a bad MSR) aborts the whole run
// like any other fault.
//
#define EXEC_ROUTINE_TIMESTAMP  0x0001   // () -> rdtsc timestamp
#define EXEC_ROUTINE_READ_MSR   0x0002   // (index) -> MSR value
#define EXEC_ROUTINE_WRITE_MSR  0x0003   // (index, value) -> 0

//
// Instruction-Based Sampling (IBS) routines (0x01xx). These let uploaded code sample a
// micro-op precisely: clear, target an op offset, start, run the op(s) under test, then
// store the captured IBS registers. The key signal for microcode RE is IbsOpMicrocode
// (the sampled op came from microcode). AMD only; IBS_SUPPORTED reports availability.
// See ExecIbs.c and Doc/zmp.md for the stored event layout.
//
#define EXEC_ROUTINE_IBS_SUPPORTED   0x0100   // () -> 1 if IBS is available, else 0
#define EXEC_ROUTINE_IBS_CLEAR       0x0101   // () -> 0   disable + invalidate + mask LVT
#define EXEC_ROUTINE_IBS_SET_OFFSET  0x0102   // (offset) -> 0   target the op `offset` ops in
#define EXEC_ROUTINE_IBS_START       0x0103   // () -> 0   enable op sampling
#define EXEC_ROUTINE_IBS_STORE       0x0104   // (dest) -> bytes written (0 if no valid sample)
#define EXEC_ROUTINE_IBS_FEATURES    0x0105   // () -> CPUID Fn8000_001B EAX (0 if unavailable)
#define EXEC_ROUTINE_IBS_STORE_EX    0x0106   // (dest, cap) -> bytes written (0 if no valid
                                              //   sample, or cap is too small for the record)

//
// One stored IBS sample: 7 raw 64-bit MSRs written to the destination by IBS_STORE,
// in this order: IBS_OP_CTL, IBS_OP_RIP, IBS_OP_DATA, IBS_OP_DATA2, IBS_OP_DATA3,
// IBS_DC_LIN_ADDR, IBS_DC_PHYS_ADDR. The host decodes the bit fields.
//
#define EXEC_IBS_EVENT_SIZE  (7 * sizeof (UINT64))

//
// One extended IBS sample, written by IBS_STORE_EX: a header, then every IBS op register in
// a fixed slot. Slot n holds data only if bit n of Present is set; a register the CPU lacks
// reads 0 with its bit clear. Version changes only on an incompatible layout change; new
// slots are appended and announced by Size. The host decodes the bit fields.
//
#define EXEC_IBS_EVENT_EX_VERSION  1

#define EXEC_IBS_SLOT_OP_CTL       0
#define EXEC_IBS_SLOT_OP_RIP       1
#define EXEC_IBS_SLOT_OP_DATA      2
#define EXEC_IBS_SLOT_OP_DATA2     3
#define EXEC_IBS_SLOT_OP_DATA3     4
#define EXEC_IBS_SLOT_DC_LIN_AD    5
#define EXEC_IBS_SLOT_DC_PHYS_AD   6
#define EXEC_IBS_SLOT_BR_TARGET    7    // if CPUID Fn8000_001B EAX BrnTrgt
#define EXEC_IBS_SLOT_OP_DATA4     8    // if CPUID Fn8000_001B EAX IbsOpData4
#define EXEC_IBS_SLOT_IBS_CTL      9
#define EXEC_IBS_SLOT_COUNT        10

typedef struct {
  UINT16    Version;                      // EXEC_IBS_EVENT_EX_VERSION
  UINT16    Size;                         // bytes in this record
  UINT32    Present;                      // bit n set: Slot[n] holds data
  UINT64    Features;                     // CPUID Fn8000_001B EAX
  UINT64    Slot[EXEC_IBS_SLOT_COUNT];    // EXEC_IBS_SLOT_* registers
} EXEC_IBS_EVENT_EX;

//
// A device routine: id plus its handler. Handlers take the exec-context and up to two
// 64-bit arguments and return a 64-bit result, all MS x64 (EFIAPI).
//
typedef VOID *(EFIAPI *EXEC_ROUTINE_FN)(
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  );

typedef struct {
  UINT64             Id;
  EXEC_ROUTINE_FN    Handler;
} EXEC_ROUTINE;

/**
  Routine gate entry (ExecRoutine.nasm). The uploaded code calls this by address with
  the id in RAX (see the routine convention above); it marshals the call to
  ExecRoutineInvoke and returns the routine's result. Not called from C; its address is
  handed to the code in EXEC_CONTEXT.RoutineGate.
**/
VOID
EFIAPI
ExecRoutineGate (
  VOID
  );

/**
  Look up routine Id and invoke its handler with (Ctx, Arg1, Arg2); returns the
  handler's result, or NULL (0) if the id is unknown. Called from the gate stub.
**/
VOID *
EFIAPI
ExecRoutineInvoke (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Id,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  );

//
// Interactive single-step session (ExecStep.c). A session runs the code on an AP that
// stays suspended between the control plane's requests: STEPSTART launches it (paused at
// the first instruction), STEPONE runs a batch of instructions and pauses again, STEPSTOP
// aborts and tears down. One session at a time; the paused/result state is read via
// ExecStepSession(). All times are microseconds (0 = wait forever).
//
EFI_STATUS
ExecStepStart (
  IN UINT32  Core,
  IN UINT64  CodeAddr,
  IN UINT64  CodeLen,
  IN UINT64  OutAddr,
  IN UINT64  OutCap,
  IN UINTN   WaitTimeoutUs
  );

EFI_STATUS
ExecStepOnce (
  IN UINT64  Budget,
  IN UINTN   WaitTimeoutUs
  );

EFI_STATUS
ExecStepStop (
  IN UINTN  WaitTimeoutUs
  );

BOOLEAN
ExecStepActive (
  VOID
  );

CONST FAULT_STEP_SESSION *
ExecStepSession (
  VOID
  );

//
// IBS routine handlers (defined in ExecIbs.c, registered in ExecRoutine.c). Each is an
// EXEC_ROUTINE_FN; see the EXEC_ROUTINE_IBS_* ids above for arguments and results.
//
VOID *EFIAPI IbsSupported (IN EXEC_CONTEXT *Ctx, IN UINT64 Arg1, IN UINT64 Arg2);
VOID *EFIAPI IbsClear (IN EXEC_CONTEXT *Ctx, IN UINT64 Arg1, IN UINT64 Arg2);
VOID *EFIAPI IbsSetOffset (IN EXEC_CONTEXT *Ctx, IN UINT64 Offset, IN UINT64 Arg2);
VOID *EFIAPI IbsStart (IN EXEC_CONTEXT *Ctx, IN UINT64 Arg1, IN UINT64 Arg2);
VOID *EFIAPI IbsStore (IN EXEC_CONTEXT *Ctx, IN UINT64 Dest, IN UINT64 Arg2);
VOID *EFIAPI IbsFeatures (IN EXEC_CONTEXT *Ctx, IN UINT64 Arg1, IN UINT64 Arg2);
VOID *EFIAPI IbsStoreEx (IN EXEC_CONTEXT *Ctx, IN UINT64 Dest, IN UINT64 Cap);

//
// Trace single-step descriptor for ExecRunOnCore. When passed, the code is run one
// instruction at a time and a register record is appended to TraceBuf for each step
// whose RIP is in [CodeLo, CodeHi); see Fault.h for the trace buffer format.
//
typedef struct {
  UINT64    CodeLo;      // in:  code range start (inclusive)
  UINT64    CodeHi;      // in:  code range end (exclusive)
  UINT8     *TraceBuf;   // in:  trace buffer base
  UINTN     TraceLen;    // in:  trace buffer size in bytes
  UINTN     Records;     // out: number of records captured
} EXEC_STEP;

//
// Hardware-breakpoint descriptor for ExecRunOnCore. The caller builds the raw debug
// registers (DR0-DR3 addresses + DR7 control, already encoded); ExecRunOnCore loads
// them on the target core before the run and clears them after. A triggered
// breakpoint raises #DB, caught and reported like any fault. Dr6 reports the debug
// status after the run (bits B0..B3 say which breakpoint fired).
//
typedef struct {
  UINT64    Dr[4];     // in:  DR0-DR3 breakpoint linear addresses
  UINT64    Dr7;       // in:  DR7 control word (enables + R/W + LEN)
  UINT64    Dr6;       // out: DR6 status after the run
} EXEC_HWBP;

//
// Outcome of an ExecRunOnCore run. A run either completed, faulted (a CPU exception
// caught by the sandbox), or timed out (the code did not return within the deadline --
// the core wedged, and recovery was attempted, see EXEC_RECOVERY_* below).
//
typedef enum {
  ExecOutcomeCompleted = 0,   // the code returned normally (Ctx->Ret / Ctx->Rdtsc valid)
  ExecOutcomeFaulted,         // the code raised a CPU exception (Result->Regs valid)
  ExecOutcomeTimedOut         // the code exceeded its timeout (see Result->Recovery)
} EXEC_OUTCOME;

//
// Which recovery rung freed a timed-out core (valid when Outcome == ExecOutcomeTimedOut).
// NONE means the core is still wedged and only a reboot will recover it.
//
#define EXEC_RECOVERY_NONE  0   // not recovered (core still wedged -> reboot needed)
#define EXEC_RECOVERY_NMI   1   // recovered in place by an injected NMI (rung 1)

//
// Result of an ExecRunOnCore run. Replaces the separate SandboxOk/Faulted/Regs outputs
// so the timeout/recovery outcome can ride alongside them.
//
typedef struct {
  EXEC_OUTCOME    Outcome;     // out: how the run ended
  BOOLEAN         SandboxOk;   // out: the fault sandbox came up on the target core
  UINT8           Recovery;    // out: EXEC_RECOVERY_* when Outcome == ExecOutcomeTimedOut
  FAULT_INFO      Regs;        // out: captured CPU state when Outcome == ExecOutcomeFaulted
} EXEC_RESULT;

/**
  Assembly trampoline: call the code at Ctx->CodeAddr with a pointer to Ctx in RAX,
  saving/restoring every register the untrusted code might clobber. Fills Ctx->Ret
  (return value) and Ctx->Rdtsc (elapsed TSC). Defined in ExecTrampoline.nasm.

  Not called directly by the control plane; use ExecRunOnCore, which wraps it in
  the per-core fault sandbox.
**/
VOID
EFIAPI
ZenExecRun (
  IN OUT EXEC_CONTEXT  *Ctx
  );

/**
  Run Ctx->CodeAddr on processor Core, inside the fault sandbox.

  For an AP target the code runs non-blocking (via MpStartApAsync) while the BSP
  watchdogs it against TimeoutUs: if the AP does not return in time it is declared
  wedged and the recovery ladder runs (rung 1: an injected NMI unwinds the run in
  place). The BSP control plane therefore stays responsive through a hang, and a
  timeout is reported as an outcome (not a reboot). A BSP target is run inline
  (you cannot watchdog yourself). The sandbox is installed on the target core first
  and the code is called under FaultProtect, so a CPU exception is caught and its
  registers captured.

  @param[in]      Core       Target processor number (from MPINFO).
  @param[in,out]  Ctx        Exec context; Ret/Rdtsc are filled on a clean return.
  @param[in,out]  Step       Trace single-step descriptor, or NULL to run normally.
                             When set, Step->Records is filled with the trace length.
  @param[in,out]  Hwbp       Hardware-breakpoint descriptor, or NULL for none. When set,
                             DR0-DR3/DR7 are loaded for the run and Hwbp->Dr6 is filled.
  @param[in]      TimeoutUs  Per-run watchdog timeout on an AP, microseconds.
  @param[out]     Result     Run outcome (completed / faulted / timed-out + recovery),
                             sandbox status, and captured registers on a fault.

  @retval EFI_SUCCESS  The run was dispatched on the core (see Result->Outcome).
  @retval other        The core was invalid or unreachable (could not dispatch).
**/
EFI_STATUS
ExecRunOnCore (
  IN     UINT32        Core,
  IN OUT EXEC_CONTEXT  *Ctx,
  IN OUT EXEC_STEP     *Step       OPTIONAL,
  IN OUT EXEC_HWBP     *Hwbp       OPTIONAL,
  IN     UINTN         TimeoutUs,
  OUT    EXEC_RESULT   *Result
  );

#endif // ZENOS_EXEC_H_
