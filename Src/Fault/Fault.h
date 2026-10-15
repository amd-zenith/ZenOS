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

/// Captured state of a CPU exception.
typedef struct {
  UINTN     Vector;     // exception vector (EFI_EXCEPTION_TYPE)
  UINT64    ErrorCode;  // exception error code, if the vector pushes one
  UINT64    Rip;        // faulting instruction pointer
  UINT64    Rsp;        // stack pointer at fault
  UINT64    Rflags;
  UINT64    Cr2;        // faulting address for #PF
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
  Short ASCII mnemonic for an exception vector, e.g. "#GP".
**/
CONST CHAR8 *
FaultName (
  IN UINTN  Vector
  );

#endif // ZENOS_FAULT_H_
