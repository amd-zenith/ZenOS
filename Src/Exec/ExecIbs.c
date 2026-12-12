/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>

#include "Exec.h"

//
// AMD Instruction-Based Sampling (IBS) op-sampling support, exposed to uploaded code as
// routines (see EXEC_ROUTINE_IBS_* in Exec.h). IBS tags one dispatched micro-op and
// records microarchitectural detail about it (notably whether it came from microcode,
// and load/store addresses) -- the instrument the reference (AngryUEFI) uses for
// microcode reverse engineering. All of this runs on the core the code runs on, since
// the IBS and APIC MSRs are per-logical-processor. AMD only.
//

#define IBS_OP_CTL       0xC0011033   // IBS execution control
#define IBS_OP_RIP       0xC0011034   // linear address of the sampled op
#define IBS_OP_DATA      0xC0011035   // branch/return info + IbsOpMicrocode
#define IBS_OP_DATA2     0xC0011036   // northbridge data source
#define IBS_OP_DATA3     0xC0011037   // load/store detail + address-valid flags
#define IBS_DC_LIN_AD    0xC0011038   // data cache linear address
#define IBS_DC_PHYS_AD   0xC0011039   // data cache physical address
#define IBS_CTL          0xC001103A   // LVT offset configuration (read-only: a write raises #GP)
#define IBS_BR_TARGET    0xC001103B   // branch target of a sampled retired branch (if BrnTrgt)
#define IBS_OP_DATA4     0xC001103D   // load resync detail (if IbsOpData4; absent on Zen+)

#define MSR_APIC_BASE    0x1B
#define APIC_X2APIC_BIT  (1ULL << 10)   // APIC base MSR: x2APIC enabled
#define APIC_LVT_IBS_OFF 0x500          // xAPIC MMIO offset of the IBS extended LVT entry
#define APIC_X2_LVT_IBS  0x850          // same register in x2APIC (MSR 0x800 + (0x500 >> 4))

#define CPUID_EXT_MAX       0x80000000       // highest extended leaf (EAX)
#define CPUID_EXT_FEATURES  0x80000001
#define CPUID_IBS_BIT       (1U << 10)       // Fn8000_0001 ECX: IBS present
#define CPUID_IBS_EXT       0x8000001B       // IBS extended-feature leaf
#define CPUID_IBS_FFV       (1U << 0)        // Fn8000_001B EAX: IBS feature flags valid
#define CPUID_IBS_OPSAM     (1U << 2)        // Fn8000_001B EAX: op sampling supported
#define CPUID_IBS_BRNTRGT   (1U << 5)        // Fn8000_001B EAX: IBS_BR_TARGET present
#define CPUID_IBS_OPDATA4   (1U << 10)       // Fn8000_001B EAX: IBS_OP_DATA4 present
#define CPUID_VENDOR_AMD_ECX  0x444D4163   // "cAMD" tail of "AuthenticAMD" (leaf 0 ECX)

STATIC_ASSERT (sizeof (EXEC_IBS_EVENT_EX) == 16 + EXEC_IBS_SLOT_COUNT * 8, "hosts parse a packed record");

//
// IBS_OP_CTL layout (AMD PPR). IbsOpMaxCnt is the sample period in dispatched ops and is
// multiplied by 16 in hardware (its low 4 bits are implied 0); IbsOpCurCnt can be preset
// to make a sample fire a chosen number of ops after enable.
//
typedef union {
  UINT64    Val;
  struct {
    UINT64    IbsOpMaxCntLow  : 16;
    UINT64    Reserved0       : 1;
    UINT64    IbsOpEn         : 1;
    UINT64    IbsOpVal        : 1;
    UINT64    IbsOpCntCtl     : 1;
    UINT64    IbsOpMaxCntHigh : 7;
    UINT64    Reserved1       : 5;
    UINT64    IbsOpCurCnt     : 27;
    UINT64    Reserved2       : 5;
  } Bits;
} IBS_OP_CTL_REG;

//
// Target sample period, in dispatched ops, used by IBS_SET_OFFSET. Small enough that a
// sample is guaranteed within a modest op sled even if the preset current-count does not
// survive the enable, large enough to target a specific op inside a short sequence.
//
#define IBS_EFFECTIVE_MAXCNT  0x10000   // 65536 ops

STATIC
BOOLEAN
IbsIsAmd (
  VOID
  )
{
  UINT32  Ecx;

  Ecx = 0;
  AsmCpuid (0, NULL, NULL, &Ecx, NULL);
  return (BOOLEAN)(Ecx == CPUID_VENDOR_AMD_ECX);
}

//
// IBS feature flags (CPUID Fn8000_001B EAX), or 0 if this is not an AMD CPU, the leaf is
// beyond the highest extended leaf, or its flags are not marked valid (IBSFFV clear).
//
STATIC
UINT32
IbsCpuFeatures (
  VOID
  )
{
  UINT32  Eax;

  if (!IbsIsAmd ()) {
    return 0;
  }

  Eax = 0;
  AsmCpuid (CPUID_EXT_MAX, &Eax, NULL, NULL, NULL);
  if (Eax < CPUID_IBS_EXT) {
    return 0;
  }

  Eax = 0;
  AsmCpuid (CPUID_IBS_EXT, &Eax, NULL, NULL, NULL);
  return ((Eax & CPUID_IBS_FFV) != 0) ? Eax : 0;
}

STATIC
BOOLEAN
IbsIsSupported (
  VOID
  )
{
  UINT32  Ecx;

  if (!IbsIsAmd ()) {
    return FALSE;
  }

  //
  // Primary signal: Fn8000_0001 ECX bit 10 (IBS present).
  //
  Ecx = 0;
  AsmCpuid (CPUID_EXT_FEATURES, NULL, NULL, &Ecx, NULL);
  if ((Ecx & CPUID_IBS_BIT) != 0) {
    return TRUE;
  }

  //
  // Fallback: firmware may clear that bit (the PPR makes it BIOS-initialised, via
  // MSR C001_1005[42]) but leave IBS functional, as on the DUT. Confirm via the IBS
  // extended-feature leaf: feature flags valid + op sampling.
  //
  return (BOOLEAN)((IbsCpuFeatures () & CPUID_IBS_OPSAM) != 0);
}

//
// Mask the IBS local-vector-table entry so a completed sample does not deliver an
// interrupt; we read the result by polling IbsOpVal instead. Handles both xAPIC (MMIO)
// and x2APIC (MSR). Runs inside the run's fault sandbox, so a stray access is contained.
//
STATIC
VOID
IbsMaskLvt (
  VOID
  )
{
  UINT64  Base;
  UINT32  Lvt;

  Base = AsmReadMsr64 (MSR_APIC_BASE);
  Lvt  = (1U << 16) | (0x4U << 8) | 0x2;   // Mask = 1, MsgType = NMI, Vector = 2

  if ((Base & APIC_X2APIC_BIT) != 0) {
    AsmWriteMsr64 (APIC_X2_LVT_IBS, Lvt);
  } else {
    volatile UINT32  *Reg = (volatile UINT32 *)(UINTN)((Base & ~(UINT64)0xFFF) + APIC_LVT_IBS_OFF);
    *Reg = Lvt;
  }
}

VOID *
EFIAPI
IbsSupported (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  )
{
  (VOID)Ctx;
  (VOID)Arg1;
  (VOID)Arg2;
  return (VOID *)(UINTN)(IbsIsSupported () ? 1 : 0);
}

VOID *
EFIAPI
IbsClear (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  )
{
  IBS_OP_CTL_REG  Ctl;

  (VOID)Ctx;
  (VOID)Arg1;
  (VOID)Arg2;

  IbsMaskLvt ();

  //
  // Disable sampling first, then (in a second write) clear the valid bit, so we never
  // re-arm sampling by accident. Count dispatched ops, not cycles.
  //
  Ctl.Val          = AsmReadMsr64 (IBS_OP_CTL);
  Ctl.Bits.IbsOpEn = 0;
  AsmWriteMsr64 (IBS_OP_CTL, Ctl.Val);

  Ctl.Val              = AsmReadMsr64 (IBS_OP_CTL);
  Ctl.Bits.IbsOpCntCtl = 1;
  Ctl.Bits.IbsOpVal    = 0;
  AsmWriteMsr64 (IBS_OP_CTL, Ctl.Val);

  //
  // Zero every sample register, so nothing from an earlier sample survives into the next:
  // the hardware is not documented to clear a register whose valid bit it leaves unset
  // (e.g. the data addresses of an op that has none). IBS_CTL is configuration and
  // read-only, and IBS_OP_DATA4 is absent on Zen+; neither is touched.
  //
  AsmWriteMsr64 (IBS_OP_RIP, 0);
  AsmWriteMsr64 (IBS_OP_DATA, 0);
  AsmWriteMsr64 (IBS_OP_DATA2, 0);
  AsmWriteMsr64 (IBS_OP_DATA3, 0);
  AsmWriteMsr64 (IBS_DC_PHYS_AD, 0);
  AsmWriteMsr64 (IBS_DC_LIN_AD, 0);
  if ((IbsCpuFeatures () & CPUID_IBS_BRNTRGT) != 0) {
    AsmWriteMsr64 (IBS_BR_TARGET, 0);
  }

  return NULL;
}

VOID *
EFIAPI
IbsSetOffset (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Offset,
  IN UINT64        Arg2
  )
{
  IBS_OP_CTL_REG  Ctl;
  UINT64          Field;
  UINT64          Cur;

  (VOID)Ctx;
  (VOID)Arg2;

  Field = IBS_EFFECTIVE_MAXCNT >> 4;              // hardware multiplies the field by 16
  Cur   = (Offset < IBS_EFFECTIVE_MAXCNT) ? (IBS_EFFECTIVE_MAXCNT - Offset) : 0;

  Ctl.Val                  = AsmReadMsr64 (IBS_OP_CTL);
  Ctl.Bits.IbsOpCurCnt     = Cur & 0x7FFFFFF;     // 27-bit
  Ctl.Bits.IbsOpMaxCntLow  = Field & 0xFFFF;
  Ctl.Bits.IbsOpMaxCntHigh = (Field >> 16) & 0x7F;
  AsmWriteMsr64 (IBS_OP_CTL, Ctl.Val);
  return NULL;
}

VOID *
EFIAPI
IbsStart (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  )
{
  IBS_OP_CTL_REG  Ctl;

  (VOID)Ctx;
  (VOID)Arg1;
  (VOID)Arg2;

  Ctl.Val              = AsmReadMsr64 (IBS_OP_CTL);
  Ctl.Bits.IbsOpEn     = 1;
  Ctl.Bits.IbsOpCntCtl = 1;
  AsmWriteMsr64 (IBS_OP_CTL, Ctl.Val);
  return NULL;
}

VOID *
EFIAPI
IbsStore (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Dest,
  IN UINT64        Arg2
  )
{
  IBS_OP_CTL_REG  Ctl;
  UINT64          *Out;

  (VOID)Ctx;
  (VOID)Arg2;

  Ctl.Val = AsmReadMsr64 (IBS_OP_CTL);
  if (Ctl.Bits.IbsOpVal == 0) {
    return NULL;   // no valid sample captured
  }

  //
  // Write the raw IBS registers to the caller-provided destination (a valid writable
  // address in its buffers). A bad address faults and is caught like any run fault.
  //
  Out    = (UINT64 *)(UINTN)Dest;
  Out[0] = Ctl.Val;
  Out[1] = AsmReadMsr64 (IBS_OP_RIP);
  Out[2] = AsmReadMsr64 (IBS_OP_DATA);
  Out[3] = AsmReadMsr64 (IBS_OP_DATA2);
  Out[4] = AsmReadMsr64 (IBS_OP_DATA3);
  Out[5] = AsmReadMsr64 (IBS_DC_LIN_AD);
  Out[6] = AsmReadMsr64 (IBS_DC_PHYS_AD);
  return (VOID *)(UINTN)EXEC_IBS_EVENT_SIZE;
}

VOID *
EFIAPI
IbsFeatures (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Arg1,
  IN UINT64        Arg2
  )
{
  (VOID)Ctx;
  (VOID)Arg1;
  (VOID)Arg2;
  return (VOID *)(UINTN)IbsCpuFeatures ();
}

VOID *
EFIAPI
IbsStoreEx (
  IN EXEC_CONTEXT  *Ctx,
  IN UINT64        Dest,
  IN UINT64        Cap
  )
{
  IBS_OP_CTL_REG     Ctl;
  EXEC_IBS_EVENT_EX  *Out;
  UINT32             Features;
  UINT32             Present;

  (VOID)Ctx;

  if (Cap < sizeof (EXEC_IBS_EVENT_EX)) {
    return NULL;   // the caller's destination cannot hold a record
  }

  Ctl.Val = AsmReadMsr64 (IBS_OP_CTL);
  if (Ctl.Bits.IbsOpVal == 0) {
    return NULL;   // no valid sample captured
  }

  //
  // The registers the hardware latches together with IbsOpVal first, as IbsStore does;
  // then the optional ones, each only if CPUID says the CPU has it (reading an absent
  // one raises #GP). A bad destination faults and is caught like any run fault.
  //
  Out                                = (EXEC_IBS_EVENT_EX *)(UINTN)Dest;
  Out->Slot[EXEC_IBS_SLOT_OP_CTL]     = Ctl.Val;
  Out->Slot[EXEC_IBS_SLOT_OP_RIP]     = AsmReadMsr64 (IBS_OP_RIP);
  Out->Slot[EXEC_IBS_SLOT_OP_DATA]    = AsmReadMsr64 (IBS_OP_DATA);
  Out->Slot[EXEC_IBS_SLOT_OP_DATA2]   = AsmReadMsr64 (IBS_OP_DATA2);
  Out->Slot[EXEC_IBS_SLOT_OP_DATA3]   = AsmReadMsr64 (IBS_OP_DATA3);
  Out->Slot[EXEC_IBS_SLOT_DC_LIN_AD]  = AsmReadMsr64 (IBS_DC_LIN_AD);
  Out->Slot[EXEC_IBS_SLOT_DC_PHYS_AD] = AsmReadMsr64 (IBS_DC_PHYS_AD);
  Present                            = (1U << EXEC_IBS_SLOT_BR_TARGET) - 1;   // slots 0-6

  Features                          = IbsCpuFeatures ();
  Out->Slot[EXEC_IBS_SLOT_BR_TARGET] = 0;
  if ((Features & CPUID_IBS_BRNTRGT) != 0) {
    Out->Slot[EXEC_IBS_SLOT_BR_TARGET] = AsmReadMsr64 (IBS_BR_TARGET);
    Present                           |= 1U << EXEC_IBS_SLOT_BR_TARGET;
  }

  Out->Slot[EXEC_IBS_SLOT_OP_DATA4] = 0;
  if ((Features & CPUID_IBS_OPDATA4) != 0) {
    Out->Slot[EXEC_IBS_SLOT_OP_DATA4] = AsmReadMsr64 (IBS_OP_DATA4);
    Present                          |= 1U << EXEC_IBS_SLOT_OP_DATA4;
  }

  Out->Slot[EXEC_IBS_SLOT_IBS_CTL] = AsmReadMsr64 (IBS_CTL);
  Present                         |= 1U << EXEC_IBS_SLOT_IBS_CTL;

  Out->Version  = EXEC_IBS_EVENT_EX_VERSION;
  Out->Size     = (UINT16)sizeof (EXEC_IBS_EVENT_EX);
  Out->Present  = Present;
  Out->Features = Features;
  return (VOID *)(UINTN)sizeof (EXEC_IBS_EVENT_EX);
}
