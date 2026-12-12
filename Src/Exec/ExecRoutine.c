/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>

#include "Exec.h"

//
// Device routines callable by uploaded code through the routine gate. Each handler is
// SMP-safe (touches only CPU instructions, no boot services or shared mutable state)
// so it can run on any core inside a run. Arguments and the result are 64-bit; the
// result is returned as a pointer-sized value in RAX.
//
// A routine runs inside the run's fault sandbox, so a fault here (e.g. an invalid MSR
// index) unwinds the whole run and is reported as a fault, exactly like a fault in the
// uploaded code itself.
//

STATIC
VOID *
EFIAPI
RoutineTimestamp (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  )
{
  (VOID)Ctx;
  (VOID)Arg1;
  (VOID)Arg2;
  return (VOID *)(UINTN)AsmReadTsc ();
}

STATIC
VOID *
EFIAPI
RoutineReadMsr (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Index,
  IN UINT64        Arg2
  )
{
  (VOID)Ctx;
  (VOID)Arg2;
  return (VOID *)(UINTN)AsmReadMsr64 ((UINT32)Index);
}

STATIC
VOID *
EFIAPI
RoutineWriteMsr (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Index,
  IN UINT64        Value
  )
{
  (VOID)Ctx;
  AsmWriteMsr64 ((UINT32)Index, Value);
  return NULL;
}

STATIC CONST EXEC_ROUTINE  mRoutines[] = {
  { EXEC_ROUTINE_TIMESTAMP,     RoutineTimestamp },
  { EXEC_ROUTINE_READ_MSR,      RoutineReadMsr   },
  { EXEC_ROUTINE_WRITE_MSR,     RoutineWriteMsr  },
  { EXEC_ROUTINE_IBS_SUPPORTED, IbsSupported     },  // IBS routines defined in ExecIbs.c
  { EXEC_ROUTINE_IBS_CLEAR,     IbsClear         },
  { EXEC_ROUTINE_IBS_SET_OFFSET, IbsSetOffset    },
  { EXEC_ROUTINE_IBS_START,     IbsStart         },
  { EXEC_ROUTINE_IBS_STORE,     IbsStore         },
  { EXEC_ROUTINE_IBS_FEATURES,  IbsFeatures      },
  { EXEC_ROUTINE_IBS_STORE_EX,  IbsStoreEx       },
};

VOID *
EFIAPI
ExecRoutineInvoke (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Id,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mRoutines); Index++) {
    if (mRoutines[Index].Id == Id) {
      return mRoutines[Index].Handler (Ctx, Arg1, Arg2);
    }
  }

  return NULL;   // unknown id
}
