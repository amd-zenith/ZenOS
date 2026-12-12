/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Zmp.h"
#include "Console/Console.h"
#include "Fault/Fault.h"
#include "Mp/Mp.h"
#include "Buffer/Buffer.h"
#include "Exec/Exec.h"

#define ZMP_MSG_TYPE_SIZE  2       // u16 little-endian message type

//
// Message types.
//
// Commands up to CPUID need no device buffer; buffer management comes next, then
// the operations that may consume a buffer.
#define ZMP_MSG_ERROR      0x0000  // device -> host: a request could not be handled
#define ZMP_MSG_PING       0x0001  // echo: response repeats the request
#define ZMP_MSG_OSINFO     0x0002  // host -> device: report ZenOS information
#define ZMP_MSG_MPINFO     0x0003  // host -> device: report the processor topology
#define ZMP_MSG_CPUID      0x0004  // host -> device: report CPU identity
#define ZMP_MSG_BUFUPLOAD  0x0005  // host -> device: store a blob into a device buffer
#define ZMP_MSG_BUFINFO    0x0006  // host -> device: report a device buffer's state
#define ZMP_MSG_BUFREAD    0x0007  // host -> device: read a device buffer's contents
#define ZMP_MSG_READMSR    0x0008  // host -> device: read an MSR on a core
#define ZMP_MSG_WRITEMSR   0x0009  // host -> device: write an MSR on a core
#define ZMP_MSG_GETREGS    0x000A  // host -> device: report a core's last-fault registers
#define ZMP_MSG_EXECUTECODE 0x000B // host -> device: run a code buffer on a core
#define ZMP_MSG_STEPSTART  0x000C  // host -> device: begin an interactive single-step session
#define ZMP_MSG_STEPONE    0x000D  // host -> device: step a batch of instructions, then pause
#define ZMP_MSG_STEPSTOP   0x000E  // host -> device: end the interactive single-step session
#define ZMP_MSG_MEMMAP     0x000F  // host -> device: dump the UEFI memory map

//
// ERROR codes (the data of an ERROR message, u16 little-endian).
//
// Ordered general-to-specific for reuse: request validation first, then a
// generic execution fault and resource errors, then the specific target
// selectors. A code is meant to be reusable across every command it can apply to.
#define ZMP_ERR_UNKNOWN_TYPE     0x0001   // unknown message type
#define ZMP_ERR_BAD_FRAME        0x0002   // frame malformed or too short to hold a type
#define ZMP_ERR_BAD_PARAM        0x0003   // a command parameter is missing/malformed/out of range
#define ZMP_ERR_EXEC_FAULT       0x0004   // a sandboxed operation raised a CPU exception (caught)
#define ZMP_ERR_UNAVAILABLE      0x0005   // a required service/protocol is unavailable
#define ZMP_ERR_BAD_CORE         0x0006   // the target core is invalid or unreachable
#define ZMP_ERR_BAD_BUFFER       0x0007   // the buffer index is out of range
#define ZMP_ERR_BUFFER_NOT_READY 0x0008   // the buffer is empty or incomplete
#define ZMP_ERR_EXEC_TIMEOUT     0x0009   // a sandboxed run exceeded its timeout; the core was recovered
#define ZMP_ERR_CORE_WEDGED      0x000A   // the core is wedged (unrecovered timeout); refused until a reset

//
// ZMP protocol version (independent of the ZenOS software version below).
//
#define ZMP_VERSION  1

//
// ZenOS software version, reported by OSINFO. GitVersion.h is generated at build time
// by PlatformBuild.py (PlatformPreBuild) from the most recent "vX.Y.Z" git tag. The
// fallback below keeps this file compilable in an editor, or in a build that skips that
// prebuild step.
//
#if defined (__has_include)
#if __has_include ("GitVersion.h")
#include "GitVersion.h"
#endif
#endif

#ifndef ZENOS_VER_MAJOR
#define ZENOS_VER_MAJOR  0
#define ZENOS_VER_MINOR  0
#define ZENOS_VER_PATCH  0
#endif

//
// Compiler build date, "Mmm dd yyyy" (day space-padded), e.g. "Oct 14 2026".
//
STATIC CONST CHAR8  mBuildDate[] = __DATE__;

//
// Parse mBuildDate into numeric year / month / day.
//
STATIC
VOID
GetBuildDate (
  OUT UINT16  *Year,
  OUT UINT8   *Month,
  OUT UINT8   *Day
  )
{
  CONST CHAR8  *Months = "JanFebMarAprMayJunJulAugSepOctNovDec";
  UINTN        Index;

  *Month = 0;
  for (Index = 0; Index < 12; Index++) {
    if ((mBuildDate[0] == Months[Index * 3]) &&
        (mBuildDate[1] == Months[Index * 3 + 1]) &&
        (mBuildDate[2] == Months[Index * 3 + 2]))
    {
      *Month = (UINT8)(Index + 1);
      break;
    }
  }

  *Day = (UINT8)(((mBuildDate[4] == ' ') ? 0 : (mBuildDate[4] - '0') * 10) +
                 (mBuildDate[5] - '0'));

  *Year = (UINT16)((mBuildDate[7] - '0') * 1000 +
                   (mBuildDate[8] - '0') * 100 +
                   (mBuildDate[9] - '0') * 10 +
                   (mBuildDate[10] - '0'));
}

//
// Build an ERROR response: [type = ZMP_MSG_ERROR][u16 code], all little-endian.
//
STATIC
EFI_STATUS
BuildError (
  OUT UINT8   *OutFrame,
  IN  UINTN   OutCapacity,
  OUT UINTN   *OutLen,
  IN  UINT16  Code
  )
{
  if (OutCapacity < ZMP_MSG_TYPE_SIZE + sizeof (UINT16)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  OutFrame[0] = (UINT8)(ZMP_MSG_ERROR & 0xFF);
  OutFrame[1] = (UINT8)(ZMP_MSG_ERROR >> 8);
  OutFrame[2] = (UINT8)(Code & 0xFF);
  OutFrame[3] = (UINT8)(Code >> 8);
  *OutLen     = ZMP_MSG_TYPE_SIZE + sizeof (UINT16);
  return EFI_SUCCESS;
}

//
// Build an OSINFO response: [type][zmp_version u8][major u8][minor u8]
// [patch u8][build_year u16 LE][build_month u8][build_day u8].
//
#define ZMP_OSINFO_DATA_SIZE  8

STATIC
EFI_STATUS
BuildOsInfo (
  OUT UINT8  *OutFrame,
  IN  UINTN  OutCapacity,
  OUT UINTN  *OutLen
  )
{
  UINT16  Year;
  UINT8   Month;
  UINT8   Day;

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + ZMP_OSINFO_DATA_SIZE) {
    return EFI_BUFFER_TOO_SMALL;
  }

  GetBuildDate (&Year, &Month, &Day);

  OutFrame[0] = (UINT8)(ZMP_MSG_OSINFO & 0xFF);
  OutFrame[1] = (UINT8)(ZMP_MSG_OSINFO >> 8);
  OutFrame[2] = (UINT8)ZMP_VERSION;
  OutFrame[3] = (UINT8)ZENOS_VER_MAJOR;
  OutFrame[4] = (UINT8)ZENOS_VER_MINOR;
  OutFrame[5] = (UINT8)ZENOS_VER_PATCH;
  OutFrame[6] = (UINT8)(Year & 0xFF);
  OutFrame[7] = (UINT8)(Year >> 8);
  OutFrame[8] = Month;
  OutFrame[9] = Day;
  *OutLen     = ZMP_MSG_TYPE_SIZE + ZMP_OSINFO_DATA_SIZE;
  return EFI_SUCCESS;
}

//
// Build a CPUID response: [type][vendor 12][signature u32 LE]
// [family u16 LE][model u8][stepping u8]. Vendor is the CPUID leaf 0 string
// (EBX, EDX, ECX); signature is CPUID leaf 1 EAX; family/model are the AMD
// effective values.
//
#define ZMP_CPUINFO_DATA_SIZE  20

STATIC
EFI_STATUS
BuildCpuInfo (
  OUT UINT8  *OutFrame,
  IN  UINTN  OutCapacity,
  OUT UINTN  *OutLen
  )
{
  UINT32  Ebx;
  UINT32  Ecx;
  UINT32  Edx;
  UINT32  Signature;
  UINT32  BaseFamily;
  UINT32  BaseModel;
  UINT32  ExtFamily;
  UINT32  ExtModel;
  UINT16  Family;
  UINT8   Model;
  UINT8   Stepping;
  UINTN   Pos;

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + ZMP_CPUINFO_DATA_SIZE) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Ebx       = 0;
  Ecx       = 0;
  Edx       = 0;
  Signature = 0;
  AsmCpuid (0, NULL, &Ebx, &Ecx, &Edx);       // vendor string: EBX, EDX, ECX
  AsmCpuid (1, &Signature, NULL, NULL, NULL); // family/model/stepping signature

  BaseFamily = (Signature >> 8) & 0xF;
  BaseModel  = (Signature >> 4) & 0xF;
  Stepping   = (UINT8)(Signature & 0xF);
  ExtFamily  = (Signature >> 20) & 0xFF;
  ExtModel   = (Signature >> 16) & 0xF;

  Family = (UINT16)((BaseFamily == 0xF) ? (BaseFamily + ExtFamily) : BaseFamily);
  Model  = (UINT8)((BaseFamily == 0xF) ? ((ExtModel << 4) | BaseModel) : BaseModel);

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_CPUID & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_CPUID >> 8);

  CopyMem (OutFrame + Pos, &Ebx, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, &Edx, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, &Ecx, sizeof (UINT32));
  Pos += sizeof (UINT32);

  OutFrame[Pos++] = (UINT8)(Signature & 0xFF);
  OutFrame[Pos++] = (UINT8)((Signature >> 8) & 0xFF);
  OutFrame[Pos++] = (UINT8)((Signature >> 16) & 0xFF);
  OutFrame[Pos++] = (UINT8)((Signature >> 24) & 0xFF);

  OutFrame[Pos++] = (UINT8)(Family & 0xFF);
  OutFrame[Pos++] = (UINT8)(Family >> 8);
  OutFrame[Pos++] = Model;
  OutFrame[Pos++] = Stepping;

  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// How long an MSR access may run on an AP before StartupThisAP gives up. A real
// access (even a faulting one, which the sandbox recovers) completes in
// microseconds; a timeout means the AP wedged, and only that AP is lost.
//
#define ZMP_MSR_CORE_TIMEOUT_US  1000000  // 1 second

//
// One MSR access, shared between request parsing and the fault-protected
// trampolines below.
//
typedef struct {
  UINT32    Index;
  UINT64    Value;
} ZMP_MSR_OP;

//
// Trampolines run under FaultProtect(): a bad MSR index (or reserved-bit write)
// raises #GP, which the sandbox catches and reports instead of hanging the box.
//
STATIC
VOID
ReadMsrProtected (
  IN VOID  *Context
  )
{
  ZMP_MSR_OP  *Op = (ZMP_MSR_OP *)Context;

  Op->Value = AsmReadMsr64 (Op->Index);
}

STATIC
VOID
WriteMsrProtected (
  IN VOID  *Context
  )
{
  ZMP_MSR_OP  *Op = (ZMP_MSR_OP *)Context;

  AsmWriteMsr64 (Op->Index, Op->Value);
}

//
// A whole MSR request as executed on a target core (by MsrCoreProc, which may run
// on an AP). All inputs and outputs travel in this one structure.
//
typedef struct {
  UINT32        Index;
  UINT64        Value;      // in: value to write; out: value read
  BOOLEAN       IsWrite;
  BOOLEAN       SandboxOk;  // out: the fault sandbox is active on the target core
  BOOLEAN       Faulted;    // out: the access raised a CPU exception
  UINTN         Vector;     // out: faulting vector when Faulted
  FAULT_INFO    Regs;       // out: captured CPU state when Faulted
} ZMP_MSR_CORE_OP;

//
// Last captured fault registers per core, served by GETREGS. Written whenever a
// sandboxed operation faults on a core; Captured stays 0 until the first fault.
// MP operations are strictly blocking, so there is no concurrent writer here.
//
STATIC FAULT_INFO  mCoreRegs[MP_MAX_CORES];

//
// Runs on the target core (inline on the BSP, or on an AP via StartupThisAP).
// Installs the fault sandbox on this core first -- each core has its own IDT --
// then performs the MSR access under FaultProtect so a #GP is contained here.
//
STATIC
VOID
EFIAPI
MsrCoreProc (
  IN VOID  *Context
  )
{
  ZMP_MSR_CORE_OP  *Op = (ZMP_MSR_CORE_OP *)Context;
  ZMP_MSR_OP       Inner;
  FAULT_INFO       Fault;

  ZeroMem (&Fault, sizeof (Fault));

  Op->SandboxOk = (BOOLEAN)(!EFI_ERROR (FaultInitCore ()));
  if (!Op->SandboxOk) {
    return; // do not touch MSRs without a net to catch a fault
  }

  Inner.Index = Op->Index;
  Inner.Value = Op->Value;

  if (Op->IsWrite) {
    Op->Faulted = (BOOLEAN)(FaultProtect (WriteMsrProtected, &Inner, &Fault) == EFI_DEVICE_ERROR);
  } else {
    Op->Faulted = (BOOLEAN)(FaultProtect (ReadMsrProtected, &Inner, &Fault) == EFI_DEVICE_ERROR);
  }

  Op->Vector = Fault.Vector;
  Op->Value  = Inner.Value;
  CopyMem (&Op->Regs, &Fault, sizeof (FAULT_INFO));
}

//
// Parse a u32 little-endian field at Frame[Offset..Offset+4).
//
STATIC
UINT32
ReadU32LE (
  IN CONST UINT8  *Frame,
  IN UINTN        Offset
  )
{
  return (UINT32)(Frame[Offset] | ((UINT32)Frame[Offset + 1] << 8) |
                  ((UINT32)Frame[Offset + 2] << 16) | ((UINT32)Frame[Offset + 3] << 24));
}

//
// Run a parsed MSR op on `Core` and map the outcome to an ERROR response, or
// return EFI_SUCCESS with Op->Value valid (for a read).
//
STATIC
EFI_STATUS
RunMsrOnCore (
  IN     UINT32            Core,
  IN OUT ZMP_MSR_CORE_OP   *Op,
  OUT    UINT8             *OutFrame,
  IN     UINTN             OutCapacity,
  OUT    UINTN             *OutLen,
  OUT    BOOLEAN           *Ok
  )
{
  EFI_STATUS  Status;

  *Ok = FALSE;

  //
  // The fault sandbox's recovery state is global and an interactive step session holds it
  // (and an AP); refuse other sandboxed operations until the session ends.
  //
  if (ExecStepActive ()) {
    ConsolePrint (L"ZMP:   busy (step session active)\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  Status = MpRunOnCore (Core, MsrCoreProc, Op, ZMP_MSR_CORE_TIMEOUT_US);
  if ((Status == EFI_NO_RESPONSE) || (Status == EFI_TIMEOUT)) {
    ConsolePrint (L"ZMP:   core %u wedged (%r)\n", Core, Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_CORE_WEDGED);
  }

  if (EFI_ERROR (Status)) {
    ConsolePrint (L"ZMP:   core %u unreachable (%r)\n", Core, Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_CORE);
  }

  if (!Op->SandboxOk) {
    ConsolePrint (L"ZMP:   fault sandbox unavailable on core %u\n", Core);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if (Op->Faulted) {
    //
    // Latch the captured registers for this core so a later GETREGS can report
    // them. Core is already a reachable processor number here (MpRunOnCore
    // validated it), hence within the mCoreRegs range.
    //
    if (Core < MP_MAX_CORES) {
      CopyMem (&mCoreRegs[Core], &Op->Regs, sizeof (FAULT_INFO));
    }

    ConsolePrint (L"ZMP:   faulted (%a)\n", FaultName (Op->Vector));
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_EXEC_FAULT);
  }

  *Ok = TRUE;
  return EFI_SUCCESS;
}

//
// READMSR: request [type][u32 core][u32 index]; response [type][u64 value], LE.
//
STATIC
EFI_STATUS
HandleReadMsr (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  ZMP_MSR_CORE_OP  Op;
  UINT32           Core;
  EFI_STATUS       Status;
  BOOLEAN          Ok;

  if (InLen < ZMP_MSG_TYPE_SIZE + 2 * sizeof (UINT32)) {
    ConsolePrint (L"ZMP: READMSR bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  Core        = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE);
  ZeroMem (&Op, sizeof (Op));
  Op.Index    = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + sizeof (UINT32));
  Op.IsWrite  = FALSE;
  ConsolePrint (L"ZMP: READMSR core %u 0x%08x\n", Core, Op.Index);

  Status = RunMsrOnCore (Core, &Op, OutFrame, OutCapacity, OutLen, &Ok);
  if (!Ok) {
    return Status;
  }

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + sizeof (UINT64)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  OutFrame[0] = (UINT8)(ZMP_MSG_READMSR & 0xFF);
  OutFrame[1] = (UINT8)(ZMP_MSG_READMSR >> 8);
  CopyMem (OutFrame + ZMP_MSG_TYPE_SIZE, &Op.Value, sizeof (UINT64)); // LE on x86
  *OutLen = ZMP_MSG_TYPE_SIZE + sizeof (UINT64);
  return EFI_SUCCESS;
}

//
// WRITEMSR: request [type][u32 core][u32 index][u64 value]; response [type].
//
STATIC
EFI_STATUS
HandleWriteMsr (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  ZMP_MSR_CORE_OP  Op;
  UINT32           Core;
  EFI_STATUS       Status;
  BOOLEAN          Ok;

  if (InLen < ZMP_MSG_TYPE_SIZE + 2 * sizeof (UINT32) + sizeof (UINT64)) {
    ConsolePrint (L"ZMP: WRITEMSR bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  Core       = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE);
  ZeroMem (&Op, sizeof (Op));
  Op.Index   = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + sizeof (UINT32));
  CopyMem (&Op.Value, InFrame + ZMP_MSG_TYPE_SIZE + 2 * sizeof (UINT32), sizeof (UINT64));
  Op.IsWrite = TRUE;
  ConsolePrint (L"ZMP: WRITEMSR core %u 0x%08x = 0x%lx\n", Core, Op.Index, Op.Value);

  Status = RunMsrOnCore (Core, &Op, OutFrame, OutCapacity, OutLen, &Ok);
  if (!Ok) {
    return Status;
  }

  if (OutCapacity < ZMP_MSG_TYPE_SIZE) {
    return EFI_BUFFER_TOO_SMALL;
  }

  OutFrame[0] = (UINT8)(ZMP_MSG_WRITEMSR & 0xFF);
  OutFrame[1] = (UINT8)(ZMP_MSG_WRITEMSR >> 8);
  *OutLen = ZMP_MSG_TYPE_SIZE;
  return EFI_SUCCESS;
}

//
// BUFUPLOAD: request [type][u16 buffer][u32 offset][u32 total][data]; response
// [type][u16 buffer][u32 received][u32 total][u8 ready][u32 crc32][u64 address], LE.
// Single-shot upload = offset 0, total = len(data), one frame. Chunked = ordered
// frames with increasing offset. The device CRC32s the buffer once complete, and
// reports its (identity-mapped, so physical) address for use with e.g. WRITEMSR.
//
#define ZMP_BUFUPLOAD_HDR  (ZMP_MSG_TYPE_SIZE + sizeof (UINT16) + 2 * sizeof (UINT32))

STATIC
EFI_STATUS
HandleBufUpload (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  EFI_STATUS    Status;
  UINT16        Index;
  UINT32        Offset;
  UINT32        Total;
  UINT32        Received;
  UINT32        Crc;
  UINT64        Address;
  BUFFER_STATE  State;
  UINTN         Pos;

  if (InLen <= ZMP_BUFUPLOAD_HDR) {
    ConsolePrint (L"ZMP: BUFUPLOAD bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  Index  = (UINT16)(InFrame[ZMP_MSG_TYPE_SIZE] | ((UINT16)InFrame[ZMP_MSG_TYPE_SIZE + 1] << 8));
  Offset = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + sizeof (UINT16));
  Total  = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + sizeof (UINT16) + sizeof (UINT32));
  ConsolePrint (L"ZMP: BUFUPLOAD buf %u off %u total %u (%u bytes)\n", Index, Offset, Total, (UINT32)(InLen - ZMP_BUFUPLOAD_HDR));

  Status = BufferUpload (Index, Offset, Total, InFrame + ZMP_BUFUPLOAD_HDR, InLen - ZMP_BUFUPLOAD_HDR);
  if (EFI_ERROR (Status)) {
    if (Status == EFI_NOT_FOUND) {
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_BUFFER);
    }

    if (Status == EFI_OUT_OF_RESOURCES) {
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
    }

    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  BufferQuery (Index, &State, &Received, &Total, &Crc, &Address);

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + sizeof (UINT16) + 2 * sizeof (UINT32) + 1 + sizeof (UINT32) + sizeof (UINT64)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_BUFUPLOAD & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_BUFUPLOAD >> 8);
  OutFrame[Pos++] = (UINT8)(Index & 0xFF);
  OutFrame[Pos++] = (UINT8)(Index >> 8);
  CopyMem (OutFrame + Pos, &Received, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, &Total, sizeof (UINT32));
  Pos += sizeof (UINT32);
  OutFrame[Pos++] = (UINT8)((State == BufferReady) ? 1 : 0);
  CopyMem (OutFrame + Pos, &Crc, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, &Address, sizeof (UINT64));
  Pos += sizeof (UINT64);
  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// BUFINFO: request [type][u16 buffer]; response
// [type][u16 buffer][u8 state][u32 length][u32 crc32][u64 address], all LE.
//
STATIC
EFI_STATUS
HandleBufInfo (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  EFI_STATUS    Status;
  UINT16        Index;
  UINT32        Received;
  UINT32        Crc;
  UINT64        Address;
  BUFFER_STATE  State;
  UINTN         Pos;

  if (InLen < ZMP_MSG_TYPE_SIZE + sizeof (UINT16)) {
    ConsolePrint (L"ZMP: BUFINFO bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  Index  = (UINT16)(InFrame[ZMP_MSG_TYPE_SIZE] | ((UINT16)InFrame[ZMP_MSG_TYPE_SIZE + 1] << 8));
  Status = BufferQuery (Index, &State, &Received, NULL, &Crc, &Address);
  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_BUFFER);
  }

  ConsolePrint (L"ZMP: BUFINFO buf %u (state %u, %u bytes)\n", Index, (UINT32)State, Received);

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + sizeof (UINT16) + 1 + 2 * sizeof (UINT32) + sizeof (UINT64)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_BUFINFO & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_BUFINFO >> 8);
  OutFrame[Pos++] = (UINT8)(Index & 0xFF);
  OutFrame[Pos++] = (UINT8)(Index >> 8);
  OutFrame[Pos++] = (UINT8)State;
  CopyMem (OutFrame + Pos, &Received, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, &Crc, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, &Address, sizeof (UINT64));
  Pos += sizeof (UINT64);
  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// BUFREAD: request [type][u16 buffer][u32 offset][u32 len]; response
// [type][u16 buffer][u32 len][data], all LE. Returns up to `len` bytes of the
// buffer's stored contents from `offset`, clamped to what is stored and to one
// frame; `offset` past the stored length is a bad parameter.
//
#define ZMP_BUFREAD_HDR  (ZMP_MSG_TYPE_SIZE + sizeof (UINT16) + 2 * sizeof (UINT32))

STATIC
EFI_STATUS
HandleBufRead (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  EFI_STATUS   Status;
  UINT16       Index;
  UINT32       Offset;
  UINT32       Len;
  UINT32       Received;
  UINT32       MaxLen;
  CONST UINT8  *Data;
  UINTN        Pos;

  if (InLen < ZMP_BUFREAD_HDR) {
    ConsolePrint (L"ZMP: BUFREAD bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  Index  = (UINT16)(InFrame[ZMP_MSG_TYPE_SIZE] | ((UINT16)InFrame[ZMP_MSG_TYPE_SIZE + 1] << 8));
  Offset = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + sizeof (UINT16));
  Len    = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + sizeof (UINT16) + sizeof (UINT32));

  Status = BufferContents (Index, &Data, &Received);
  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_BUFFER);
  }

  ConsolePrint (L"ZMP: BUFREAD buf %u off %u len %u (have %u)\n", Index, Offset, Len, Received);

  if (Offset > Received) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  //
  // Clamp to what is stored and to what fits in one response frame.
  //
  if (Len > Received - Offset) {
    Len = Received - Offset;
  }

  MaxLen = (UINT32)(OutCapacity - (ZMP_MSG_TYPE_SIZE + sizeof (UINT16) + sizeof (UINT32)));
  if (Len > MaxLen) {
    Len = MaxLen;
  }

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_BUFREAD & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_BUFREAD >> 8);
  OutFrame[Pos++] = (UINT8)(Index & 0xFF);
  OutFrame[Pos++] = (UINT8)(Index >> 8);
  CopyMem (OutFrame + Pos, &Len, sizeof (UINT32));
  Pos += sizeof (UINT32);
  if ((Len > 0) && (Data != NULL)) {
    CopyMem (OutFrame + Pos, Data + Offset, Len);
    Pos += Len;
  }

  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// MPINFO: request empty; response [type][u32 count][u32 bsp_index] followed by
// `count` per-core records (all little-endian):
//   [u64 apic_id][u32 flags][u32 package][u32 core][u32 thread]   (24 bytes each)
// `flags` are the EFI StatusFlag bits: bit0 BSP, bit1 enabled, bit2 healthy.
//
#define ZMP_CORE_REC_SIZE  (sizeof (UINT64) + 4 * sizeof (UINT32))

STATIC
EFI_STATUS
HandleMpInfo (
  OUT UINT8  *OutFrame,
  IN  UINTN  OutCapacity,
  OUT UINTN  *OutLen
  )
{
  MP_TOPOLOGY  Topo;
  EFI_STATUS   Status;
  UINTN        Pos;
  UINTN        Index;
  UINT32       U32;

  Status = MpGetTopology (&Topo);
  if (EFI_ERROR (Status)) {
    ConsolePrint (L"ZMP: MPINFO unavailable (%r)\n", Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  ConsolePrint (L"ZMP: MPINFO (%u cores, BSP %u)\n", (UINT32)Topo.Count, (UINT32)Topo.BspIndex);

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + 2 * sizeof (UINT32) + Topo.Count * ZMP_CORE_REC_SIZE) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_MPINFO & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_MPINFO >> 8);

  U32 = (UINT32)Topo.Count;
  CopyMem (OutFrame + Pos, &U32, sizeof (UINT32));
  Pos += sizeof (UINT32);
  U32 = (UINT32)Topo.BspIndex;
  CopyMem (OutFrame + Pos, &U32, sizeof (UINT32));
  Pos += sizeof (UINT32);

  for (Index = 0; Index < Topo.Count; Index++) {
    CopyMem (OutFrame + Pos, &Topo.Cores[Index].ApicId, sizeof (UINT64));
    Pos += sizeof (UINT64);
    CopyMem (OutFrame + Pos, &Topo.Cores[Index].Flags, sizeof (UINT32));
    Pos += sizeof (UINT32);
    CopyMem (OutFrame + Pos, &Topo.Cores[Index].Package, sizeof (UINT32));
    Pos += sizeof (UINT32);
    CopyMem (OutFrame + Pos, &Topo.Cores[Index].Core, sizeof (UINT32));
    Pos += sizeof (UINT32);
    CopyMem (OutFrame + Pos, &Topo.Cores[Index].Thread, sizeof (UINT32));
    Pos += sizeof (UINT32);
  }

  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// MEMMAP: dump the UEFI memory map. Request is just [type]. Response is
// [type][u32 total][u32 returned] then `returned` records, each 32 bytes:
// [u32 EfiMemoryType][u32 reserved=0][u64 PhysicalStart][u64 NumberOfPages][u64 Attribute].
// `returned` is capped to what fits one frame; `total` is the full descriptor count
// so the host can tell if it was truncated. Used to locate the reserved regions the
// firmware carved near the top of DRAM (PSP/SMU/CC6), which are not reflected in the
// DRAM-map MSRs or the DF DRAM limit.
//
#define ZMP_MEMMAP_REC_SIZE  (2 * sizeof (UINT32) + 3 * sizeof (UINT64))   // 32 bytes

STATIC
EFI_STATUS
HandleMemMap (
  OUT UINT8  *OutFrame,
  IN  UINTN  OutCapacity,
  OUT UINTN  *OutLen
  )
{
  EFI_STATUS             Status;
  EFI_MEMORY_DESCRIPTOR  *Map;
  EFI_MEMORY_DESCRIPTOR  *Desc;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  DescSize;
  UINT32                 DescVer;
  UINTN                  Total;
  UINTN                  Fits;
  UINTN                  Returned;
  UINTN                  Pos;
  UINT8                  *Cur;
  UINT32                 U32;

  //
  // Size query, then allocate with slack (allocating the buffer itself perturbs the
  // map, so leave room for a few more descriptors), then the real call.
  //
  MapSize = 0;
  Map     = NULL;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVer);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    ConsolePrint (L"ZMP: MEMMAP size query failed (%r)\n", Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  MapSize += 8 * DescSize;
  Status   = gBS->AllocatePool (EfiBootServicesData, MapSize, (VOID **)&Map);
  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVer);
  if (EFI_ERROR (Status)) {
    gBS->FreePool (Map);
    ConsolePrint (L"ZMP: MEMMAP failed (%r)\n", Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  Total = (DescSize != 0) ? (MapSize / DescSize) : 0;
  Fits  = (OutCapacity - (ZMP_MSG_TYPE_SIZE + 2 * sizeof (UINT32))) / ZMP_MEMMAP_REC_SIZE;
  Returned = (Total < Fits) ? Total : Fits;

  ConsolePrint (L"ZMP: MEMMAP (%u descriptors, returning %u)\n", (UINT32)Total, (UINT32)Returned);

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_MEMMAP & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_MEMMAP >> 8);
  U32 = (UINT32)Total;
  CopyMem (OutFrame + Pos, &U32, sizeof (UINT32));
  Pos += sizeof (UINT32);
  U32 = (UINT32)Returned;
  CopyMem (OutFrame + Pos, &U32, sizeof (UINT32));
  Pos += sizeof (UINT32);

  Cur = (UINT8 *)Map;
  for (UINTN I = 0; I < Returned; I++, Cur += DescSize) {
    Desc = (EFI_MEMORY_DESCRIPTOR *)Cur;
    U32  = (UINT32)Desc->Type;
    CopyMem (OutFrame + Pos, &U32, sizeof (UINT32));
    Pos += sizeof (UINT32);
    U32 = 0;   // reserved
    CopyMem (OutFrame + Pos, &U32, sizeof (UINT32));
    Pos += sizeof (UINT32);
    CopyMem (OutFrame + Pos, &Desc->PhysicalStart, sizeof (UINT64));
    Pos += sizeof (UINT64);
    CopyMem (OutFrame + Pos, &Desc->NumberOfPages, sizeof (UINT64));
    Pos += sizeof (UINT64);
    CopyMem (OutFrame + Pos, &Desc->Attribute, sizeof (UINT64));
    Pos += sizeof (UINT64);
  }

  gBS->FreePool (Map);
  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// GETREGS: request [type][u32 core]; response [type][u32 core] followed by the
// core's last captured fault state as a packed FAULT_INFO (27 u64 fields, LE).
// The registers come from the most recent sandboxed operation that faulted on
// that core; Captured is 0 if none has faulted since boot. GETREGS never runs
// code on the target core, so it works even for a core that is wedged.
//
STATIC
EFI_STATUS
HandleGetRegs (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  MP_TOPOLOGY  Topo;
  EFI_STATUS   Status;
  UINT32       Core;
  UINTN        Pos;

  if (InLen < ZMP_MSG_TYPE_SIZE + sizeof (UINT32)) {
    ConsolePrint (L"ZMP: GETREGS bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  Core = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE);

  Status = MpGetTopology (&Topo);
  if (EFI_ERROR (Status)) {
    ConsolePrint (L"ZMP: GETREGS unavailable (%r)\n", Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if ((Core >= Topo.Count) || (Core >= MP_MAX_CORES)) {
    ConsolePrint (L"ZMP: GETREGS bad core %u\n", Core);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_CORE);
  }

  ConsolePrint (L"ZMP: GETREGS core %u (captured %u)\n", Core, (UINT32)mCoreRegs[Core].Captured);

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + sizeof (UINT32) + sizeof (FAULT_INFO)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_GETREGS & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_GETREGS >> 8);
  CopyMem (OutFrame + Pos, &Core, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, &mCoreRegs[Core], sizeof (FAULT_INFO)); // packed, LE on x86
  Pos += sizeof (FAULT_INFO);
  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// EXECUTECODE: run a code buffer on a chosen core inside the fault sandbox.
// Request:  [type][u32 core][u16 code_buf][u16 out_buf][u32 timeout_us][u32 flags].
// Response: [type][u8 faulted][u8 vector][u64 rdtsc][u64 rax] then, when faulted,
// the captured register block (FAULT_INFO, 27 u64 LE). A caught CPU exception is a
// normal response (faulted = 1 with the register block), not an ERROR. The code is
// entered with a pointer to its exec-context in RAX and its return value (RAX) comes
// back as `rax`; `rdtsc` is the elapsed TSC across the run (both 0 when faulted).
// Bulk output is written by the code into out_buf and read back with BUFREAD.
//
// With the STEP flag the code is single-stepped: a register trace is written into
// out_buf (the code gets no output buffer of its own) and read back with BUFREAD; the
// trace buffer is [u32 count][u32 record_size][records...]. A software breakpoint is
// just an int3 (0xCC) byte in the code: it raises #BP, reported like any caught fault
// (faulted = 1, vector = 3) with the registers at the breakpoint.
//
// Hardware breakpoints are an optional list appended after the fixed request fields:
// [u8 count][count x (u64 addr, u8 rw, u8 len)], up to 4. rw is 0 execute, 1 write,
// 3 read/write; len is 1/2/4/8 (ignored for execute). They are loaded into DR0-DR3/DR7
// on the target core for the run and cleared after; a hit raises #DB, reported like a
// caught fault (vector 1) with the registers, and DR6 (which breakpoint) in the
// response. Hardware breakpoints cannot be combined with STEP.
//
#define ZMP_EXEC_REQ_SIZE          (ZMP_MSG_TYPE_SIZE + sizeof (UINT32) + 2 * sizeof (UINT16) + 2 * sizeof (UINT32))
#define ZMP_EXEC_DEFAULT_TIMEOUT   1000000    // 1 s when the request says 0
#define ZMP_EXEC_MAX_TIMEOUT       10000000   // 10 s cap so a run cannot wedge control for long
#define ZMP_EXEC_FLAG_STEP         0x1        // trace single-step (matches EXEC_FLAG_STEP)
#define ZMP_EXEC_FLAG_ALL          (ZMP_EXEC_FLAG_STEP)
#define ZMP_EXEC_MAX_BP            4           // DR0-DR3
#define ZMP_EXEC_BP_REC_SIZE       (sizeof (UINT64) + 2)   // u64 addr + u8 rw + u8 len
#define ZMP_EXEC_BP_RW_EXEC        0
#define ZMP_EXEC_BP_RW_WRITE       1
#define ZMP_EXEC_BP_RW_RW          3

//
// Parse the optional hardware-breakpoint list appended to an EXECUTECODE request and
// encode it into DR0-DR3 + DR7. Returns EFI_SUCCESS with *Count breakpoints (0 if none
// are appended), or EFI_INVALID_PARAMETER if the list is malformed/out of range.
//
STATIC
EFI_STATUS
ParseHwBreakpoints (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT EXEC_HWBP    *Hwbp,
  OUT UINTN        *Count
  )
{
  UINTN   N;
  UINTN   Index;
  UINTN   Off;
  UINT64  Dr7;

  *Count = 0;
  ZeroMem (Hwbp, sizeof (*Hwbp));

  if (InLen <= ZMP_EXEC_REQ_SIZE) {
    return EFI_SUCCESS;   // no breakpoint list appended
  }

  N = InFrame[ZMP_EXEC_REQ_SIZE];   // u8 count
  if (N == 0) {
    return EFI_SUCCESS;
  }

  if (N > ZMP_EXEC_MAX_BP) {
    return EFI_INVALID_PARAMETER;
  }

  if (InLen < ZMP_EXEC_REQ_SIZE + 1 + N * ZMP_EXEC_BP_REC_SIZE) {
    return EFI_INVALID_PARAMETER;
  }

  Dr7 = (UINT64)BIT10;   // reserved, must be written as 1
  Off = ZMP_EXEC_REQ_SIZE + 1;
  for (Index = 0; Index < N; Index++) {
    UINT64  Addr;
    UINT8   Rw;
    UINT8   Len;
    UINT32  RwBits;
    UINT32  LenBits;

    CopyMem (&Addr, InFrame + Off, sizeof (UINT64));   // LE on x86
    Rw  = InFrame[Off + 8];
    Len = InFrame[Off + 9];
    Off += ZMP_EXEC_BP_REC_SIZE;

    if (Rw == ZMP_EXEC_BP_RW_EXEC) {
      RwBits  = 0;
      LenBits = 0;   // execute breakpoints must use LEN = 1 byte
    } else if ((Rw == ZMP_EXEC_BP_RW_WRITE) || (Rw == ZMP_EXEC_BP_RW_RW)) {
      RwBits = (Rw == ZMP_EXEC_BP_RW_WRITE) ? 1 : 3;
      switch (Len) {
        case 1:  LenBits = 0; break;
        case 2:  LenBits = 1; break;
        case 8:  LenBits = 2; break;
        case 4:  LenBits = 3; break;
        default: return EFI_INVALID_PARAMETER;
      }
    } else {
      return EFI_INVALID_PARAMETER;
    }

    Hwbp->Dr[Index] = Addr;
    Dr7            |= (UINT64)1 << (2 * Index);           // local enable L(i)
    Dr7            |= (UINT64)RwBits << (16 + 4 * Index);  // R/W(i)
    Dr7            |= (UINT64)LenBits << (18 + 4 * Index); // LEN(i)
  }

  Hwbp->Dr7 = Dr7;
  *Count    = N;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
HandleExecCode (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  EXEC_CONTEXT  Ctx;
  EXEC_STEP     StepDesc;
  EXEC_STEP     *StepPtr;
  EXEC_HWBP     HwbpDesc;
  EXEC_HWBP     *HwbpPtr;
  EXEC_RESULT   Run;
  UINTN         BpCount;
  FAULT_INFO    Regs;
  EFI_STATUS    Status;
  UINT32        Core;
  UINT16        CodeBuf;
  UINT16        OutBuf;
  UINT32        Timeout;
  UINT32        Flags;
  UINT32        CodeReceived;
  UINT32        OutCap;
  UINT64        CodeAddr;
  UINT64        OutAddr;
  UINT64        Dr6;
  BUFFER_STATE  CodeState;
  BOOLEAN       Faulted;
  UINTN         Pos;

  if (InLen < ZMP_EXEC_REQ_SIZE) {
    ConsolePrint (L"ZMP: EXECUTECODE bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  //
  // An interactive step session holds the (global) fault sandbox and an AP; refuse a
  // separate sandboxed run until it ends.
  //
  if (ExecStepActive ()) {
    ConsolePrint (L"ZMP: EXECUTECODE busy (step session active)\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  Core    = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE);
  CodeBuf = (UINT16)(InFrame[ZMP_MSG_TYPE_SIZE + 4] | ((UINT16)InFrame[ZMP_MSG_TYPE_SIZE + 5] << 8));
  OutBuf  = (UINT16)(InFrame[ZMP_MSG_TYPE_SIZE + 6] | ((UINT16)InFrame[ZMP_MSG_TYPE_SIZE + 7] << 8));
  Timeout = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + 8);
  Flags   = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE + 12);

  ConsolePrint (L"ZMP: EXECUTECODE core %u code %u out %u\n", Core, (UINT32)CodeBuf, (UINT32)OutBuf);

  //
  // Reject unknown flag bits so a host does not assume unimplemented behavior
  // silently took effect.
  //
  if ((Flags & ~(UINT32)ZMP_EXEC_FLAG_ALL) != 0) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  //
  // Parse any appended hardware-breakpoint list. They cannot be combined with STEP
  // (in step mode every #DB is a single-step trap, which would swallow the breakpoint).
  //
  Status = ParseHwBreakpoints (InFrame, InLen, &HwbpDesc, &BpCount);
  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  if ((BpCount > 0) && ((Flags & ZMP_EXEC_FLAG_STEP) != 0)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  //
  // The output buffer is zeroed on prepare, so it must not alias the code buffer.
  //
  if (CodeBuf == OutBuf) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  //
  // Resolve the code buffer: it must exist and be fully uploaded.
  //
  Status = BufferQuery (CodeBuf, &CodeState, &CodeReceived, NULL, NULL, &CodeAddr);
  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_BUFFER);
  }

  if ((CodeState != BufferReady) || (CodeReceived == 0) || (CodeAddr == 0)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BUFFER_NOT_READY);
  }

  //
  // Prepare the output buffer (allocate/zero, mark fully readable for BUFREAD).
  //
  Status = BufferPrepareOutput (OutBuf, &OutAddr, &OutCap);
  if (Status == EFI_NOT_FOUND) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_BUFFER);
  }

  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if (Timeout == 0) {
    Timeout = ZMP_EXEC_DEFAULT_TIMEOUT;
  } else if (Timeout > ZMP_EXEC_MAX_TIMEOUT) {
    Timeout = ZMP_EXEC_MAX_TIMEOUT;
  }

  ZeroMem (&Ctx, sizeof (Ctx));
  Ctx.CodeAddr = CodeAddr;
  Ctx.OutAddr  = OutAddr;
  Ctx.OutLen   = OutCap;
  Ctx.CoreId   = Core;

  //
  // Trace single-step: the output buffer holds the register trace instead of the
  // code's own output, so clear the code's view of it and point the tracer at it.
  //
  StepPtr = NULL;
  if ((Flags & ZMP_EXEC_FLAG_STEP) != 0) {
    Ctx.OutAddr = 0;
    Ctx.OutLen  = 0;

    ZeroMem (&StepDesc, sizeof (StepDesc));
    StepDesc.CodeLo   = CodeAddr;
    StepDesc.CodeHi   = CodeAddr + CodeReceived;
    StepDesc.TraceBuf = (UINT8 *)(UINTN)OutAddr;
    StepDesc.TraceLen = OutCap;
    StepPtr           = &StepDesc;
  }

  HwbpPtr = (BpCount > 0) ? &HwbpDesc : NULL;

  ZeroMem (&Regs, sizeof (Regs));
  Status = ExecRunOnCore (Core, &Ctx, StepPtr, HwbpPtr, Timeout, &Run);
  if (Status == EFI_NO_RESPONSE) {
    ConsolePrint (L"ZMP:   core %u is wedged; refused (reset needed)\n", Core);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_CORE_WEDGED);
  }

  if (EFI_ERROR (Status)) {
    ConsolePrint (L"ZMP:   core %u unreachable (%r)\n", Core, Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_CORE);
  }

  Dr6 = (HwbpPtr != NULL) ? HwbpDesc.Dr6 : 0;

  if (!Run.SandboxOk) {
    ConsolePrint (L"ZMP:   fault sandbox unavailable on core %u\n", Core);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if (Run.Outcome == ExecOutcomeTimedOut) {
    //
    // The run hung the core and the device tried to recover it (rung 1: NMI). Tell the
    // host which way it went, so it never has to probe the core to find out: a
    // recovered core takes the next run (0x0009), a wedged one is refused until a reset
    // (0x000A, and every later request for that core gets the same answer).
    //
    if (Run.Recovery == EXEC_RECOVERY_NMI) {
      ConsolePrint (L"ZMP:   core %u timed out (recovered by NMI)\n", Core);
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_EXEC_TIMEOUT);
    }

    ConsolePrint (L"ZMP:   core %u timed out (still wedged; reset needed)\n", Core);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_CORE_WEDGED);
  }

  Faulted = (BOOLEAN)(Run.Outcome == ExecOutcomeFaulted);
  if (Faulted) {
    CopyMem (&Regs, &Run.Regs, sizeof (FAULT_INFO));

    //
    // Latch the registers so GETREGS(core) reports the same state.
    //
    if (Core < MP_MAX_CORES) {
      CopyMem (&mCoreRegs[Core], &Regs, sizeof (FAULT_INFO));
    }

    ConsolePrint (L"ZMP:   code faulted (%a) at rip 0x%lx (dr6 0x%lx)\n", FaultName (Regs.Vector), Regs.Rip, Dr6);
  } else if (StepPtr != NULL) {
    ConsolePrint (L"ZMP:   code stepped, ret 0x%lx, %u trace records\n", Ctx.Ret, (UINT32)StepPtr->Records);
  } else {
    ConsolePrint (L"ZMP:   code ok, ret 0x%lx, %lu ticks\n", Ctx.Ret, Ctx.Rdtsc);
  }

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + 2 + 3 * sizeof (UINT64) + (Faulted ? sizeof (FAULT_INFO) : 0)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_EXECUTECODE & 0xFF);
  OutFrame[Pos++] = (UINT8)(ZMP_MSG_EXECUTECODE >> 8);
  OutFrame[Pos++] = (UINT8)(Faulted ? 1 : 0);
  OutFrame[Pos++] = (UINT8)(Faulted ? Regs.Vector : 0);
  CopyMem (OutFrame + Pos, &Ctx.Rdtsc, sizeof (UINT64));
  Pos += sizeof (UINT64);
  CopyMem (OutFrame + Pos, &Ctx.Ret, sizeof (UINT64));
  Pos += sizeof (UINT64);
  CopyMem (OutFrame + Pos, &Dr6, sizeof (UINT64));
  Pos += sizeof (UINT64);
  if (Faulted) {
    CopyMem (OutFrame + Pos, &Regs, sizeof (FAULT_INFO)); // packed, LE on x86
    Pos += sizeof (FAULT_INFO);
  }

  *OutLen = Pos;
  return EFI_SUCCESS;
}

//
// Interactive single-step (step 8). STEPSTART begins a session on an AP (paused at the
// first instruction), STEPONE runs a batch of instructions and pauses again, STEPSTOP ends
// it. STEPSTART/STEPONE reply with [u32 status][u64 steps][u64 ret][FAULT_INFO regs] (the
// paused or final state); STEPSTOP replies with [u32 result] (0 = clean teardown).
//
#define ZMP_STEP_TIMEOUT  10000000   // 10 s wait for a pause / batch / teardown

STATIC
EFI_STATUS
BuildStepResponse (
  IN  UINT16  Type,
  OUT UINT8   *OutFrame,
  IN  UINTN   OutCapacity,
  OUT UINTN   *OutLen
  )
{
  CONST FAULT_STEP_SESSION  *S = ExecStepSession ();
  UINT32                    Status32;
  UINTN                     Pos;

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + sizeof (UINT32) + 2 * sizeof (UINT64) + sizeof (FAULT_INFO)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Status32        = (UINT32)S->Status;
  Pos             = 0;
  OutFrame[Pos++] = (UINT8)(Type & 0xFF);
  OutFrame[Pos++] = (UINT8)(Type >> 8);
  CopyMem (OutFrame + Pos, &Status32, sizeof (UINT32));
  Pos += sizeof (UINT32);
  CopyMem (OutFrame + Pos, (VOID *)&S->Steps, sizeof (UINT64));
  Pos += sizeof (UINT64);
  CopyMem (OutFrame + Pos, (VOID *)&S->Ret, sizeof (UINT64));
  Pos += sizeof (UINT64);
  CopyMem (OutFrame + Pos, (VOID *)&S->Regs, sizeof (FAULT_INFO));
  Pos += sizeof (FAULT_INFO);
  *OutLen = Pos;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
HandleStepStart (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  EFI_STATUS    Status;
  UINT32        Core;
  UINT16        CodeBuf;
  UINT16        OutBuf;
  UINT32        CodeReceived;
  UINT32        OutCap;
  UINT64        CodeAddr;
  UINT64        OutAddr;
  BUFFER_STATE  CodeState;

  if (InLen < ZMP_MSG_TYPE_SIZE + sizeof (UINT32) + 2 * sizeof (UINT16)) {
    ConsolePrint (L"ZMP: STEPSTART bad parameters\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  if (ExecStepActive ()) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  Core    = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE);
  CodeBuf = (UINT16)(InFrame[ZMP_MSG_TYPE_SIZE + 4] | ((UINT16)InFrame[ZMP_MSG_TYPE_SIZE + 5] << 8));
  OutBuf  = (UINT16)(InFrame[ZMP_MSG_TYPE_SIZE + 6] | ((UINT16)InFrame[ZMP_MSG_TYPE_SIZE + 7] << 8));

  if (CodeBuf == OutBuf) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  Status = BufferQuery (CodeBuf, &CodeState, &CodeReceived, NULL, NULL, &CodeAddr);
  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_BUFFER);
  }

  if ((CodeState != BufferReady) || (CodeReceived == 0) || (CodeAddr == 0)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BUFFER_NOT_READY);
  }

  Status = BufferPrepareOutput (OutBuf, &OutAddr, &OutCap);
  if (Status == EFI_NOT_FOUND) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_BUFFER);
  }

  if (EFI_ERROR (Status)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  ConsolePrint (L"ZMP: STEPSTART core %u code %u out %u\n", Core, (UINT32)CodeBuf, (UINT32)OutBuf);

  Status = ExecStepStart (Core, CodeAddr, CodeReceived, OutAddr, OutCap, ZMP_STEP_TIMEOUT);
  if (EFI_ERROR (Status)) {
    if (Status == EFI_NO_RESPONSE) {
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_CORE_WEDGED);
    }

    if ((Status == EFI_INVALID_PARAMETER) || (Status == EFI_NOT_FOUND)) {
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_CORE);
    }

    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if (ExecStepSession ()->Status == FAULT_STEP_STATUS_SANDBOX_FAIL) {
    ExecStepStop (ZMP_STEP_TIMEOUT);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  return BuildStepResponse (ZMP_MSG_STEPSTART, OutFrame, OutCapacity, OutLen);
}

STATIC
EFI_STATUS
HandleStepOne (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  EFI_STATUS  Status;
  UINT64      Budget;

  if (!ExecStepActive ()) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if (InLen < ZMP_MSG_TYPE_SIZE + sizeof (UINT64)) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_PARAM);
  }

  CopyMem (&Budget, InFrame + ZMP_MSG_TYPE_SIZE, sizeof (UINT64));

  Status = ExecStepOnce (Budget, ZMP_STEP_TIMEOUT);
  if (Status == EFI_TIMEOUT) {
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  //
  // EFI_SUCCESS (paused/finished) or EFI_NOT_READY (already finished): report the state.
  //
  return BuildStepResponse (ZMP_MSG_STEPONE, OutFrame, OutCapacity, OutLen);
}

STATIC
EFI_STATUS
HandleStepStop (
  OUT UINT8  *OutFrame,
  IN  UINTN  OutCapacity,
  OUT UINTN  *OutLen
  )
{
  EFI_STATUS  Status;
  UINT32      Result;

  Status = ExecStepStop (ZMP_STEP_TIMEOUT);
  Result = EFI_ERROR (Status) ? 1 : 0;   // 1 = could not cleanly stop (AP wedged)

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + sizeof (UINT32)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  OutFrame[0] = (UINT8)(ZMP_MSG_STEPSTOP & 0xFF);
  OutFrame[1] = (UINT8)(ZMP_MSG_STEPSTOP >> 8);
  CopyMem (OutFrame + ZMP_MSG_TYPE_SIZE, &Result, sizeof (UINT32));
  *OutLen = ZMP_MSG_TYPE_SIZE + sizeof (UINT32);
  return EFI_SUCCESS;
}

EFI_STATUS
ZmpDispatch (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  UINT16  Type;

  if (InLen < ZMP_MSG_TYPE_SIZE) {
    ConsolePrint (L"ZMP: bad frame\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_FRAME);
  }

  Type = (UINT16)(InFrame[0] | (InFrame[1] << 8));

  switch (Type) {
    case ZMP_MSG_PING:
      ConsolePrint (L"ZMP: PING\n");
      //
      // Echo: the response is the same message (type + data).
      //
      if (InLen > OutCapacity) {
        return EFI_BUFFER_TOO_SMALL;
      }

      CopyMem (OutFrame, InFrame, InLen);
      *OutLen = InLen;
      return EFI_SUCCESS;

    case ZMP_MSG_OSINFO:
      ConsolePrint (L"ZMP: OSINFO\n");
      return BuildOsInfo (OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_MPINFO:
      return HandleMpInfo (OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_CPUID:
      ConsolePrint (L"ZMP: CPUID\n");
      return BuildCpuInfo (OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_BUFUPLOAD:
      return HandleBufUpload (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_BUFINFO:
      return HandleBufInfo (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_BUFREAD:
      return HandleBufRead (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_READMSR:
      return HandleReadMsr (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_WRITEMSR:
      return HandleWriteMsr (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_GETREGS:
      return HandleGetRegs (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_EXECUTECODE:
      return HandleExecCode (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_STEPSTART:
      return HandleStepStart (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_STEPONE:
      return HandleStepOne (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_STEPSTOP:
      return HandleStepStop (OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_MEMMAP:
      return HandleMemMap (OutFrame, OutCapacity, OutLen);

    default:
      ConsolePrint (L"ZMP: unknown command 0x%04x\n", (UINT32)Type);
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNKNOWN_TYPE);
  }
}
