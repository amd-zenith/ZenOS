/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CpuExceptionHandlerLib.h>
#include <Protocol/Cpu.h>

#include "Fault.h"

STATIC BASE_LIBRARY_JUMP_BUFFER  mJump;
STATIC FAULT_INFO                mFault;
STATIC BOOLEAN                   mArmed = FALSE;

//
// Single-step (#DB) mode. A #DB is normally a real fault (unwound like any other),
// but while a step mode is armed it is a single-step trap: the handler records it
// and RESUMES (handler return -> iretq), leaving the saved RFLAGS.TF set so the next
// instruction traps too, until a stop condition clears TF and execution continues.
//   Count: count traps up to a limit, then stop (the FaultStepSelfTest resume probe).
//   Trace: while the trapped RIP is inside a code range, append a register record to
//          a trace buffer; stop when RIP leaves the range, the buffer fills, or a real
//          (non-#DB) fault occurs.
//   Interactive: pause at each step and hand control to the BSP across ZMP requests,
//          driven through a shared FAULT_STEP_SESSION (step 8).
//
typedef enum {
  FaultStepOff = 0,
  FaultStepCount,
  FaultStepTrace,
  FaultStepInteractive
} FAULT_STEP_MODE;

STATIC volatile FAULT_STEP_MODE  mStepMode = FaultStepOff;

// Count mode.
STATIC volatile UINTN  mStepCount = 0;
STATIC UINTN           mStepLimit = 0;

// Trace mode.
STATIC UINT64          mTraceLo;           // code range [mTraceLo, mTraceHi)
STATIC UINT64          mTraceHi;
STATIC UINT8           *mTraceHdr;         // trace buffer base (8-byte header)
STATIC UINT8           *mTraceRec;         // record area (mTraceHdr + 8)
STATIC UINTN           mTraceCap;          // record-area capacity in bytes
STATIC UINTN           mTraceOff;          // next write offset in the record area
STATIC volatile UINTN  mTraceNum;          // records written

// Interactive mode (session owned by the Exec layer; handler drives it).
STATIC FAULT_STEP_SESSION  *mIntSession = NULL;

//
// The trap flag bit in RFLAGS.
//
#define FAULT_RFLAGS_TF  BIT8

//
// How many single-step traps FaultStepSelfTest counts before stopping. Must stay
// below the NOP sled length in FaultStep.nasm so stepping always stops inside it.
//
#define FAULT_STEP_LIMIT  8

//
// One trace record: 18 UINT64 fields in this fixed order (kept in sync with the host
// client's trace parser): Rip, Rflags, then the 16 GPRs Rax..R15.
//
#define FAULT_TRACE_FIELDS  18
#define FAULT_TRACE_REC_SIZE  (FAULT_TRACE_FIELDS * sizeof (UINT64))

//
// Vector 1 (#DB) single-step helper, defined in FaultStep.nasm.
//
VOID
EFIAPI
FaultStepTrigger (
  VOID
  );

//
// IRETQ to the next instruction, defined in FaultStep.nasm: ends the NMI blocking an
// NMI handler leaves behind when the sandbox unwinds it with LongJump.
//
VOID
EFIAPI
FaultIretToSelf (
  VOID
  );

//
// Only CPU exceptions live in IDT vectors 0-31. Everything at 32+ is an external
// interrupt (timer, NIC, ...) owned by the firmware; we snapshot those gates and
// put them back after InitializeCpuExceptionHandlers (which otherwise rewrites
// the whole IDT and would kill timer-driven services such as the network stack).
//
#define FAULT_FIRST_EXTERNAL_VECTOR  32
STATIC IA32_IDT_GATE_DESCRIPTOR  mIdtBackup[256];

//
// Common recoverable CPU fault vectors. #DF (8) and #MC (18) are deliberately
// excluded: they run on special stacks and are not safe to unwind from.
//
STATIC CONST EFI_EXCEPTION_TYPE  mVectors[] = {
  0, 1, 2, 3, 4, 5, 6, 7, 10, 11, 12, 13, 14, 16, 17, 19   // 1 = #DB (single-step), 2 = NMI (unwedge signal), 3 = #BP (int3 breakpoint)
};

//
// Copy the full register set from an exception context into a FAULT_INFO.
//
STATIC
VOID
FaultCapture (
  OUT FAULT_INFO              *Info,
  IN  EFI_SYSTEM_CONTEXT_X64  *Ctx,
  IN  UINT64                  Vector
  )
{
  Info->Captured  = 1;
  Info->Vector    = Vector;
  Info->ErrorCode = Ctx->ExceptionData;
  Info->Rip       = Ctx->Rip;
  Info->Rflags    = Ctx->Rflags;
  Info->Rax       = Ctx->Rax;
  Info->Rbx       = Ctx->Rbx;
  Info->Rcx       = Ctx->Rcx;
  Info->Rdx       = Ctx->Rdx;
  Info->Rsi       = Ctx->Rsi;
  Info->Rdi       = Ctx->Rdi;
  Info->Rbp       = Ctx->Rbp;
  Info->Rsp       = Ctx->Rsp;
  Info->R8        = Ctx->R8;
  Info->R9        = Ctx->R9;
  Info->R10       = Ctx->R10;
  Info->R11       = Ctx->R11;
  Info->R12       = Ctx->R12;
  Info->R13       = Ctx->R13;
  Info->R14       = Ctx->R14;
  Info->R15       = Ctx->R15;
  Info->Cr0       = Ctx->Cr0;
  Info->Cr2       = Ctx->Cr2;
  Info->Cr3       = Ctx->Cr3;
  Info->Cr4       = Ctx->Cr4;
  Info->Cs        = Ctx->Cs;
  Info->Ss        = Ctx->Ss;
}

STATIC
VOID
EFIAPI
FaultHandler (
  IN CONST EFI_EXCEPTION_TYPE  InterruptType,
  IN EFI_SYSTEM_CONTEXT        SystemContext
  )
{
  EFI_SYSTEM_CONTEXT_X64  *Ctx = SystemContext.SystemContextX64;

  //
  // Single-step trap (#DB) while a step mode is armed: handle it and RESUME (return
  // from the handler -> the EDK2 stub does iretq back into the stepped code). Leave
  // the saved RFLAGS.TF set to keep stepping; clear it to stop. This resume path is
  // distinct from the LongJump-out recovery used for real faults below.
  //
  if ((InterruptType == 1) && (mStepMode != FaultStepOff)) {   // 1 = #DB
    if (mStepMode == FaultStepCount) {
      mStepCount++;
      if (mStepCount >= mStepLimit) {
        Ctx->Rflags &= ~(UINT64)FAULT_RFLAGS_TF;
      }

      return;
    }

    if (mStepMode == FaultStepTrace) {
      //
      // Trace mode: record each step whose RIP is inside the code range. When RIP
      // leaves the range (the code returned or jumped out) or the buffer is full, stop
      // stepping so the rest runs normally.
      //
      if ((Ctx->Rip >= mTraceLo) && (Ctx->Rip < mTraceHi) &&
          (mTraceOff + FAULT_TRACE_REC_SIZE <= mTraceCap))
      {
        UINT64  *Rec = (UINT64 *)(mTraceRec + mTraceOff);

        Rec[0]  = Ctx->Rip;
        Rec[1]  = Ctx->Rflags;
        Rec[2]  = Ctx->Rax;
        Rec[3]  = Ctx->Rbx;
        Rec[4]  = Ctx->Rcx;
        Rec[5]  = Ctx->Rdx;
        Rec[6]  = Ctx->Rsi;
        Rec[7]  = Ctx->Rdi;
        Rec[8]  = Ctx->Rbp;
        Rec[9]  = Ctx->Rsp;
        Rec[10] = Ctx->R8;
        Rec[11] = Ctx->R9;
        Rec[12] = Ctx->R10;
        Rec[13] = Ctx->R11;
        Rec[14] = Ctx->R12;
        Rec[15] = Ctx->R13;
        Rec[16] = Ctx->R14;
        Rec[17] = Ctx->R15;

        mTraceOff += FAULT_TRACE_REC_SIZE;
        mTraceNum++;
      } else {
        Ctx->Rflags &= ~(UINT64)FAULT_RFLAGS_TF;   // stop: left the code or buffer full
      }

      return;
    }

    //
    // Interactive mode: capture this step, and if RIP has left the code let it run out
    // (clear TF; the AP proc reports DONE_RET). Otherwise consume one step of the batch
    // budget; when the budget is spent, pause and hand control to the BSP, spin-waiting
    // for the next command (STEP refills the budget, STOP unwinds the run).
    //
    if ((mStepMode == FaultStepInteractive) && (mIntSession != NULL)) {
      FAULT_STEP_SESSION  *S = mIntSession;

      FaultCapture (&S->Regs, Ctx, 1);   // 1 = #DB
      S->Steps++;

      if ((Ctx->Rip < S->CodeLo) || (Ctx->Rip >= S->CodeHi)) {
        Ctx->Rflags &= ~(UINT64)FAULT_RFLAGS_TF;   // left the code -> let it return
        return;
      }

      if (S->Budget > 0) {
        S->Budget--;
        if (S->Budget != 0) {
          return;   // more of this batch to run (TF stays set)
        }
      }

      //
      // Batch complete: pause and wait for the BSP's next command.
      //
      S->Status = FAULT_STEP_STATUS_PAUSED;
      for ( ; ;) {
        UINT32  Cmd = S->Cmd;

        if (Cmd == FAULT_STEP_CMD_STOP) {
          S->Cmd    = FAULT_STEP_CMD_NONE;
          S->Status = FAULT_STEP_STATUS_DONE_STOP;
          mArmed    = FALSE;
          LongJump (&mJump, 1);   // unwind out of the run
        }

        if (Cmd == FAULT_STEP_CMD_STEP) {
          S->Cmd = FAULT_STEP_CMD_NONE;   // the BSP set Budget and Status=RUNNING already
          return;                          // resume (TF stays set)
        }

        CpuPause ();
      }
    }

    return;
  }

  FaultCapture (&mFault, Ctx, (UINT64)InterruptType);

  if (mArmed) {
    mArmed = FALSE;
    //
    // Unwind straight back to FaultProtect. Do NOT return into the exception
    // dispatcher, and do NOT touch the console or any boot service from here:
    // an exception fires at an arbitrary instruction with interrupts disabled,
    // so those calls can deadlock.
    //
    // For an NMI (vector 2) this is the watchdog's "unwedge" signal reaching a core
    // stuck in a protected run: unwinding it frees the core without a reboot.
    //
    LongJump (&mJump, 1); // does not return
  }

  //
  // An unexpected NMI (vector 2) with no armed run: this is the unwedge signal
  // arriving at a core that is NOT in a protected run -- e.g. it finished the run
  // just as the watchdog fired, or a stray NMI. Resume rather than halt a healthy
  // core. (An armed NMI is unwound by LongJump instead; FaultProtect then does an
  // IRET so the core takes the next NMI too.)
  //
  if (InterruptType == 2) {   // NMI
    return;
  }

  //
  // Any other fault with no armed recovery point (a bug in the control plane).
  // There is nothing safe to do, so halt rather than silently continue.
  //
  CpuDeadLoop ();
}

//
// Install EDK2's exception stubs on the CURRENT core's IDT, preserving the
// external-interrupt gates (32+).
//
// We deliberately do NOT use EFI_CPU_ARCH_PROTOCOL.RegisterInterruptHandler: on
// the target DUT's OEM firmware that dispatch calls our handler but then treats
// the exception as fatal regardless (a returning or long-jumping handler never
// recovers -- confirmed on hardware). InitializeCpuExceptionHandlers wires EDK2's
// well-behaved stubs into the IDT, after which our handler is reached and a long
// jump out of it unwinds cleanly.
//
// Caveat: InitializeCpuExceptionHandlers rewrites EVERY IDT entry, not just the
// exception vectors (0-31). That would redirect the firmware's timer and device
// interrupts (32+) into our exception stubs and stall timer-driven services
// (DHCP/TCP). Since it patches the IDT in place, we snapshot the table first and
// restore the external-interrupt gates (32+) afterwards. mIdtBackup is scratch
// for this call only (each core captures and restores its own gates).
//
STATIC
EFI_STATUS
FaultInstallOnThisCore (
  VOID
  )
{
  EFI_STATUS                Status;
  IA32_DESCRIPTOR           Idtr;
  IA32_IDT_GATE_DESCRIPTOR  *Idt;
  UINTN                     Count;

  AsmReadIdtr (&Idtr);
  Idt   = (IA32_IDT_GATE_DESCRIPTOR *)(UINTN)Idtr.Base;
  Count = (Idtr.Limit + 1) / sizeof (IA32_IDT_GATE_DESCRIPTOR);
  if (Count > ARRAY_SIZE (mIdtBackup)) {
    Count = ARRAY_SIZE (mIdtBackup);
  }

  CopyMem (mIdtBackup, Idt, Count * sizeof (IA32_IDT_GATE_DESCRIPTOR));

  Status = InitializeCpuExceptionHandlers (NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Count > FAULT_FIRST_EXTERNAL_VECTOR) {
    CopyMem (
      &Idt[FAULT_FIRST_EXTERNAL_VECTOR],
      &mIdtBackup[FAULT_FIRST_EXTERNAL_VECTOR],
      (Count - FAULT_FIRST_EXTERNAL_VECTOR) * sizeof (IA32_IDT_GATE_DESCRIPTOR)
      );
  }

  return EFI_SUCCESS;
}

EFI_STATUS
FaultInit (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       Index;

  //
  // Install the stubs on the BSP's IDT, then register our handler for each
  // sandboxed vector. Registration is global (shared by every core's stubs), so
  // it is done once here; APs only need FaultInitCore() to patch their own IDT.
  //
  Status = FaultInstallOnThisCore ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; Index < ARRAY_SIZE (mVectors); Index++) {
    Status = RegisterCpuInterruptHandler (mVectors[Index], FaultHandler);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
FaultInitCore (
  VOID
  )
{
  return FaultInstallOnThisCore ();
}

EFI_STATUS
FaultProtect (
  IN  FAULT_PROTECTED_FN  Func,
  IN  VOID                *Context,
  OUT FAULT_INFO          *Info
  )
{
  BOOLEAN  IntState;

  ZeroMem (&mFault, sizeof (mFault));
  IntState = GetInterruptState ();

  if (SetJump (&mJump) == 0) {
    //
    // Armed path: run the protected function.
    //
    mArmed = TRUE;
    Func (Context);
    mArmed = FALSE;
    return EFI_SUCCESS;
  }

  //
  // Recovery path: the handler long-jumped back after a fault. An NMI (the
  // watchdog's unwedge signal) leaves NMIs blocked on this core until an IRET, so
  // do one now; otherwise the next unwedge NMI would be held back and fire later
  // inside an unrelated run. The exception gate cleared IF, so then restore the
  // caller's interrupt state.
  //
  if (mFault.Vector == 2) {
    FaultIretToSelf ();
  }

  if (IntState) {
    EnableInterrupts ();
  } else {
    DisableInterrupts ();
  }

  if (Info != NULL) {
    CopyMem (Info, &mFault, sizeof (mFault));
  }

  return EFI_DEVICE_ERROR;
}

VOID
FaultGetLast (
  OUT FAULT_INFO  *Info
  )
{
  if (Info != NULL) {
    CopyMem (Info, &mFault, sizeof (mFault));
  }
}

//
// Volatile so the compiler cannot fold the divide-by-zero below at build time.
//
STATIC volatile UINTN  mZero = 0;

STATIC
VOID
FaultSelfTestTrigger (
  IN VOID  *Context
  )
{
  volatile UINTN  Val;

  (VOID)Context;

  //
  // Trigger a fault that occurs on every target. An invalid RDMSR raises #GP on
  // real AMD hardware, but some environments (e.g. QEMU) silently return 0 for
  // unknown MSRs, so follow it with an integer divide-by-zero (#DE), which is
  // reached only if the RDMSR did not fault and raises a fault everywhere.
  //
  (VOID)AsmReadMsr64 (0xFFFFFFFF); // #GP on real hardware
  Val = 1 / mZero;                 // #DE if we got this far (e.g. under QEMU)
  (VOID)Val;
}

EFI_STATUS
FaultSelfTest (
  OUT FAULT_INFO  *Info
  )
{
  return FaultProtect (FaultSelfTestTrigger, NULL, Info);
}

//
// Flag set after the stepped sled returns, so the self-test can confirm execution
// resumed all the way through rather than diverging or hanging.
//
STATIC volatile BOOLEAN  mStepCompleted = FALSE;

STATIC
VOID
FaultStepProtected (
  IN VOID  *Context
  )
{
  (VOID)Context;

  FaultStepTrigger ();   // arm TF, run the sled; #DB traps are counted and resumed
  mStepCompleted = TRUE; // reached only if every step resumed correctly
}

EFI_STATUS
FaultStepSelfTest (
  OUT UINTN    *Steps      OPTIONAL,
  OUT BOOLEAN  *Completed  OPTIONAL
  )
{
  EFI_STATUS  Status;

  mStepCount     = 0;
  mStepLimit     = FAULT_STEP_LIMIT;
  mStepCompleted = FALSE;

  //
  // Run under the sandbox so a real exception during the test is still caught. A #DB
  // is handled by the step path (count + resume); any other fault unwinds as usual.
  //
  mStepMode = FaultStepCount;
  Status    = FaultProtect (FaultStepProtected, NULL, NULL);
  mStepMode = FaultStepOff;

  if (Steps != NULL) {
    *Steps = mStepCount;
  }

  if (Completed != NULL) {
    *Completed = mStepCompleted;
  }

  return Status;
}

VOID
FaultStepBeginTrace (
  IN UINT64  CodeLo,
  IN UINT64  CodeHi,
  IN UINT8   *Buffer,
  IN UINTN   BufLen
  )
{
  //
  // Reserve an 8-byte header ([u32 count][u32 record_size]); records follow it. If the
  // buffer cannot even hold the header, disable recording (stepping still resumes).
  //
  if ((Buffer != NULL) && (BufLen >= sizeof (UINT64))) {
    mTraceHdr = Buffer;
    mTraceRec = Buffer + sizeof (UINT64);
    mTraceCap = BufLen - sizeof (UINT64);
  } else {
    mTraceHdr = NULL;
    mTraceRec = NULL;
    mTraceCap = 0;
  }

  mTraceLo  = CodeLo;
  mTraceHi  = CodeHi;
  mTraceOff = 0;
  mTraceNum = 0;

  mStepMode = FaultStepTrace;   // arm last; the trampoline sets TF to start tracing
}

UINTN
FaultStepEndTrace (
  VOID
  )
{
  UINTN  Count;

  mStepMode = FaultStepOff;
  Count     = mTraceNum;

  //
  // Write the trace header: [u32 record_count][u32 record_size].
  //
  if (mTraceHdr != NULL) {
    ((UINT32 *)mTraceHdr)[0] = (UINT32)Count;
    ((UINT32 *)mTraceHdr)[1] = (UINT32)FAULT_TRACE_REC_SIZE;
  }

  return Count;
}

VOID
FaultInteractiveBegin (
  IN FAULT_STEP_SESSION  *Session
  )
{
  mIntSession = Session;
  mStepMode   = FaultStepInteractive;   // arm last; the trampoline sets TF to start
}

VOID
FaultInteractiveEnd (
  VOID
  )
{
  mStepMode   = FaultStepOff;
  mIntSession = NULL;
}

CONST CHAR8 *
FaultName (
  IN UINTN  Vector
  )
{
  switch (Vector) {
    case 0:  return "#DE";
    case 1:  return "#DB";
    case 3:  return "#BP";
    case 4:  return "#OF";
    case 5:  return "#BR";
    case 6:  return "#UD";
    case 7:  return "#NM";
    case 8:  return "#DF";
    case 10: return "#TS";
    case 11: return "#NP";
    case 12: return "#SS";
    case 13: return "#GP";
    case 14: return "#PF";
    case 16: return "#MF";
    case 17: return "#AC";
    case 18: return "#MC";
    case 19: return "#XM";
    default: return "#??";
  }
}
