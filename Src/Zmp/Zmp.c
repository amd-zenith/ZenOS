/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>

#include "Zmp.h"
#include "Console/Console.h"
#include "Fault/Fault.h"
#include "Mp/Mp.h"
#include "Ucode/Ucode.h"

#define ZMP_MSG_TYPE_SIZE  2       // u16 little-endian message type

//
// Message types.
//
#define ZMP_MSG_ERROR     0x0000   // device -> host: a request could not be handled
#define ZMP_MSG_PING      0x0001   // echo: response repeats the request
#define ZMP_MSG_OSINFO    0x0002   // host -> device: report ZenOS information
#define ZMP_MSG_MPINFO    0x0003   // host -> device: report the processor topology
#define ZMP_MSG_CPUID     0x0004   // host -> device: report CPU identity
#define ZMP_MSG_READMSR    0x0005  // host -> device: read an MSR on a core
#define ZMP_MSG_WRITEMSR   0x0006  // host -> device: write an MSR on a core
#define ZMP_MSG_APPLYUCODE 0x0007  // host -> device: apply a microcode patch on a core

//
// ERROR codes (the data of an ERROR message, u16 little-endian).
//
#define ZMP_ERR_UNKNOWN_TYPE  0x0001
#define ZMP_ERR_BAD_REQUEST   0x0002
#define ZMP_ERR_MSR_FAULT     0x0003   // the MSR access raised a CPU exception
#define ZMP_ERR_UNAVAILABLE   0x0004   // a required service/protocol is unavailable
#define ZMP_ERR_BAD_CORE      0x0005   // the target core is invalid or unreachable

//
// Version info reported by OSINFO.
//
#define ZMP_VERSION      1   // ZMP protocol version
#define ZENOS_VER_MAJOR  0   // keep in sync with ZenOS.inf VERSION_STRING
#define ZENOS_VER_MINOR  0
#define ZENOS_VER_PATCH  1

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
  UINT32     Index;
  UINT64     Value;      // in: value to write; out: value read
  BOOLEAN    IsWrite;
  BOOLEAN    SandboxOk;  // out: the fault sandbox is active on the target core
  BOOLEAN    Faulted;    // out: the access raised a CPU exception
  UINTN      Vector;     // out: faulting vector when Faulted
} ZMP_MSR_CORE_OP;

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

  Status = MpRunOnCore (Core, MsrCoreProc, Op, ZMP_MSR_CORE_TIMEOUT_US);
  if (EFI_ERROR (Status)) {
    ConsolePrint (L"ZMP:   core %u unreachable (%r)\n", Core, Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_CORE);
  }

  if (!Op->SandboxOk) {
    ConsolePrint (L"ZMP:   fault sandbox unavailable on core %u\n", Core);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if (Op->Faulted) {
    ConsolePrint (L"ZMP:   faulted (%a)\n", FaultName (Op->Vector));
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_MSR_FAULT);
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
    ConsolePrint (L"ZMP: READMSR bad request\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_REQUEST);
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
    ConsolePrint (L"ZMP: WRITEMSR bad request\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_REQUEST);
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
// APPLYUCODE: request [type][u32 core][patch bytes]; response
// [type][u64 old_rev][u64 new_rev] (patch level before/after, read on the core).
//
STATIC
EFI_STATUS
HandleApplyUcode (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  )
{
  UCODE_RESULT  Res;
  CONST UINT8   *Patch;
  UINTN         PatchLen;
  UINT32        Core;
  EFI_STATUS    Status;

  if (InLen <= ZMP_MSG_TYPE_SIZE + sizeof (UINT32)) {
    ConsolePrint (L"ZMP: APPLYUCODE bad request\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_REQUEST);
  }

  Core     = ReadU32LE (InFrame, ZMP_MSG_TYPE_SIZE);
  Patch    = InFrame + ZMP_MSG_TYPE_SIZE + sizeof (UINT32);
  PatchLen = InLen - ZMP_MSG_TYPE_SIZE - sizeof (UINT32);
  ConsolePrint (L"ZMP: APPLYUCODE core %u (%u bytes)\n", Core, (UINT32)PatchLen);

  Status = UcodeApply (Core, Patch, PatchLen, &Res);
  if (EFI_ERROR (Status)) {
    if (Status == EFI_BAD_BUFFER_SIZE) {
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_REQUEST);
    }
    if (Status == EFI_OUT_OF_RESOURCES) {
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
    }
    ConsolePrint (L"ZMP:   core %u unreachable (%r)\n", Core, Status);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_CORE);
  }

  if (!Res.SandboxOk) {
    ConsolePrint (L"ZMP:   fault sandbox unavailable on core %u\n", Core);
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNAVAILABLE);
  }

  if (Res.Faulted) {
    ConsolePrint (L"ZMP:   faulted (%a)\n", FaultName (Res.Vector));
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_MSR_FAULT);
  }

  ConsolePrint (L"ZMP:   patch level 0x%lx -> 0x%lx\n", Res.OldRev, Res.NewRev);

  if (OutCapacity < ZMP_MSG_TYPE_SIZE + 2 * sizeof (UINT64)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  OutFrame[0] = (UINT8)(ZMP_MSG_APPLYUCODE & 0xFF);
  OutFrame[1] = (UINT8)(ZMP_MSG_APPLYUCODE >> 8);
  CopyMem (OutFrame + ZMP_MSG_TYPE_SIZE, &Res.OldRev, sizeof (UINT64));
  CopyMem (OutFrame + ZMP_MSG_TYPE_SIZE + sizeof (UINT64), &Res.NewRev, sizeof (UINT64));
  *OutLen = ZMP_MSG_TYPE_SIZE + 2 * sizeof (UINT64);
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
    ConsolePrint (L"ZMP: bad request\n");
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_REQUEST);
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

    case ZMP_MSG_READMSR:
      return HandleReadMsr (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_WRITEMSR:
      return HandleWriteMsr (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    case ZMP_MSG_APPLYUCODE:
      return HandleApplyUcode (InFrame, InLen, OutFrame, OutCapacity, OutLen);

    default:
      ConsolePrint (L"ZMP: unknown command 0x%04x\n", (UINT32)Type);
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNKNOWN_TYPE);
  }
}
