# ZenOS Message Protocol

**Version:** 1

This is the specification for the protocol exposed by ZenOS to control a machine from a remote host.

## 1. TCP transport

ZMP runs over TCP on port 23117.

## 2. Frame

A frame is an opaque sequence of bytes, delimited with a length prefix.

| Offset | Size        | Field       | Description                                                          |
| -----: | ----------- | ----------- | -------------------------------------------------------------------- |
|      0 | 2           | `frame_len` | Byte length of `frame`, unsigned little-endian; excludes this field. |
|      2 | `frame_len` | `frame`     | Opaque frame bytes handed to the upper layer.                        |

The receiver reads 2 bytes to obtain the frame length, then reads exactly that many bytes of the frame and forwards it to the next layer.

The device accepts frames up to 32768 bytes.
A larger `frame_len` closes the connection.

## 3. Message

A frame carries a message: a type followed by message-specific data.
Responses are messages too, framed the same way.

| Offset | Size | Field  | Description                           |
| -----: | ---- | ------ | ------------------------------------- |
|      0 | 2    | `type` | Message type, unsigned little-endian. |
|      2 | ...  | `data` | Message-specific payload.             |

A bad or unknown message returns an ERROR (3.1).

### 3.1 ERROR (`type` = 0x0000)

Sent by the device when a request cannot be handled.
`data` is a u16 little-endian error code:

| Code   | Meaning                                                          |
| ------ | ---------------------------------------------------------------- |
| 0x0001 | Unknown message type.                                            |
| 0x0002 | Bad frame (malformed or too short to contain a message type).    |
| 0x0003 | Bad command parameter (missing, malformed, or out of range).     |
| 0x0004 | A sandboxed operation raised a CPU exception (e.g. #GP), caught. |
| 0x0005 | A required service or protocol is unavailable.                   |
| 0x0006 | The target core is invalid or unreachable.                       |
| 0x0007 | The buffer index is out of range.                                |
| 0x0008 | The buffer is empty or incomplete.                               |
| 0x0009 | A sandboxed run exceeded its timeout; the core was recovered.    |
| 0x000A | The core is wedged (a run hung it and recovery failed); refused. |

### 3.2 PING (`type` = 0x0001)

The response repeats the request: same `type`, same `data`.

### 3.3 OSINFO (`type` = 0x0002)

Request `data` is empty.
The response `data` is a fixed binary structure.
Offsets are within `data`, after the `type`:

| Offset | Size | Field         | Description             |
| -----: | ---- | ------------- | ----------------------- |
|      0 | 1    | `zmp_version` | ZMP protocol version.   |
|      1 | 1    | `ver_major`   | ZenOS version, major.   |
|      2 | 1    | `ver_minor`   | ZenOS version, minor.   |
|      3 | 1    | `ver_patch`   | ZenOS version, patch.   |
|      4 | 2    | `build_year`  | Build year (e.g. 2026). |
|      6 | 1    | `build_month` | Build month (1-12).     |
|      7 | 1    | `build_day`   | Build day (1-31).       |

`ver_major/minor/patch` are derived at build time from the most recent `vX.Y.Z` git tag.

### 3.4 MPINFO (`type` = 0x0003)

Report the device's processor topology (from `EFI_MP_SERVICES_PROTOCOL`).
Request `data` is empty.
If multi-processor services are unavailable, the device replies with ERROR code 0x0004.

The response `data` is a header followed by `count` fixed-size core records (all multi-byte fields little-endian).
Offsets are within `data`, after the `type`:

| Offset | Size | Field   | Description                             |
| -----: | ---- | ------- | --------------------------------------- |
|      0 | 4    | `count` | Number of core records that follow.     |
|      4 | 4    | `bsp`   | Processor number of the bootstrap core. |

Each core record is 24 bytes:

| Offset | Size | Field     | Description                                        |
| -----: | ---- | --------- | -------------------------------------------------- |
|      0 | 8    | `apic_id` | Local APIC ID.                                     |
|      8 | 4    | `flags`   | Status bits: bit0 BSP, bit1 enabled, bit2 healthy (cleared for a wedged core, see 0x000A). |
|     12 | 4    | `package` | Physical package number.                           |
|     16 | 4    | `core`    | Physical core number within the package.           |
|     20 | 4    | `thread`  | Logical thread number within the core.             |

A record's `index` in the list is its processor number (as used by future per-core commands).

### 3.5 CPUID (`type` = 0x0004)

Request `data` is empty.
The response `data` is a fixed binary structure.
Offsets are within `data`, after the `type`:

| Offset | Size | Field       | Description                                                           |
| -----: | ---- | ----------- | --------------------------------------------------------------------- |
|      0 | 12   | `vendor`    | CPUID leaf 0 vendor string (e.g. `AuthenticAMD`), not NUL-terminated. |
|     12 | 4    | `signature` | CPUID leaf 1 EAX (encodes family/model/stepping).                     |
|     16 | 2    | `family`    | Effective CPU family.                                                 |
|     18 | 1    | `model`     | Effective CPU model.                                                  |
|     19 | 1    | `stepping`  | CPU stepping.                                                         |

### 3.6 BUFUPLOAD (`type` = 0x0005)

Store a blob into one of the device's fixed buffers for later reuse. The device has
a small pool of page-aligned buffers, each up to 16 KiB. A blob can then be used by
other commands via its reported `address`, for example to apply microcode (WRITEMSR
the address to 0xC0010020) or to run as code later.

A buffer is filled in one shot (`offset` = 0, `total` = `len(data)`, one frame) or
in ordered chunks (increasing `offset`, equal to the bytes already received, with a
constant `total`). When `offset + len(data)` reaches `total` the buffer becomes
*ready* and the device computes a CRC32 over its contents (standard IEEE CRC-32).
The `address` is the buffer's device address; UEFI identity-maps memory, so it is
also the physical address other commands need.

Errors: 0x0007 buffer index out of range, 0x0003 bad `total`/`offset`/ordering.

Request `data`:

| Offset | Size   | Field    | Description                               |
| -----: | ------ | -------- | ----------------------------------------- |
|      0 | 2      | `buffer` | Target buffer index, little-endian.       |
|      2 | 4      | `offset` | Byte offset to write at, little-endian.   |
|      6 | 4      | `total`  | Full blob size, little-endian (<= 16384). |
|     10 | *rest* | `data`   | Chunk bytes (`offset + len <= total`).    |

Response `data`:

| Offset | Size | Field      | Description                                                       |
| -----: | ---- | ---------- | ----------------------------------------------------------------- |
|      0 | 2    | `buffer`   | Buffer index, little-endian.                                      |
|      2 | 4    | `received` | Bytes stored so far, little-endian.                               |
|      6 | 4    | `total`    | Full blob size, little-endian.                                    |
|     10 | 1    | `ready`    | 1 when `received == total`, else 0.                               |
|     11 | 4    | `crc32`    | CRC32 of the buffer when ready, else 0.                           |
|     15 | 8    | `address`  | Buffer device/physical address, little-endian (0 if unallocated). |

### 3.7 BUFINFO (`type` = 0x0006)

Report a buffer's state. Errors: 0x0007 buffer index out of range.

Request `data`:

| Offset | Size | Field    | Description                  |
| -----: | ---- | -------- | ---------------------------- |
|      0 | 2    | `buffer` | Buffer index, little-endian. |

Response `data`:

| Offset | Size | Field     | Description                                                       |
| -----: | ---- | --------- | ----------------------------------------------------------------- |
|      0 | 2    | `buffer`  | Buffer index, little-endian.                                      |
|      2 | 1    | `state`   | 0 empty, 1 filling, 2 ready.                                      |
|      3 | 4    | `length`  | Bytes stored, little-endian.                                      |
|      7 | 4    | `crc32`   | CRC32 when ready, else 0, little-endian.                          |
|     11 | 8    | `address` | Buffer device/physical address, little-endian (0 if unallocated). |

### 3.8 BUFREAD (`type` = 0x0007)

Read back a buffer's stored contents. Returns up to `len` bytes from `offset`,
clamped to what is stored and to one frame, so a large read is done over several
requests (loop until the returned `len` is 0). `offset` past the stored length is a
bad parameter. Errors: 0x0007 buffer index out of range, 0x0003 `offset` past the
stored length.

Request `data`:

| Offset | Size | Field    | Description                     |
| -----: | ---- | -------- | ------------------------------- |
|      0 | 2    | `buffer` | Buffer index, little-endian.    |
|      2 | 4    | `offset` | Start offset, little-endian.    |
|      6 | 4    | `len`    | Bytes requested, little-endian. |

Response `data`:

| Offset | Size  | Field    | Description                                   |
| -----: | ----- | -------- | --------------------------------------------- |
|      0 | 2     | `buffer` | Buffer index, little-endian.                  |
|      2 | 4     | `len`    | Bytes returned, little-endian (<= requested). |
|      6 | `len` | `data`   | The buffer bytes starting at `offset`.        |

### 3.9 READMSR (`type` = 0x0008)

Read a Model-Specific Register on a chosen core (`core` is a processor number from MPINFO).
It runs under the fault sandbox:
  - A faulting read replies with ERROR code 0x0004
  - An invalid/unreachable core replies with 0x0006
  - A wedged core, or a read that hangs its core, replies with 0x000A

Request `data`:

| Offset | Size | Field   | Description                              |
| -----: | ---- | ------- | ---------------------------------------- |
|      0 | 4    | `core`  | Target processor number, little-endian.  |
|      4 | 4    | `index` | MSR index (ECX), unsigned little-endian. |

Response `data`:

| Offset | Size | Field   | Description                                  |
| -----: | ---- | ------- | -------------------------------------------- |
|      0 | 8    | `value` | MSR value (EDX:EAX), unsigned little-endian. |

### 3.10 WRITEMSR (`type` = 0x0009)

Write a Model-Specific Register on a chosen core (`core` is a processor number from MPINFO).
It runs under the fault sandbox:
  - A faulting write replies with ERROR code 0x0004
  - An invalid/unreachable core replies with 0x0006
  - A wedged core, or a write that hangs its core, replies with 0x000A
On success the response `data` is empty.

Request `data`:

| Offset | Size | Field   | Description                                       |
| -----: | ---- | ------- | ------------------------------------------------- |
|      0 | 4    | `core`  | Target processor number, little-endian.           |
|      4 | 4    | `index` | MSR index (ECX), unsigned little-endian.          |
|      8 | 8    | `value` | Value to write (EDX:EAX), unsigned little-endian. |

Response `data` is empty (`type` = 0x0009 with no payload).

### 3.11 GETREGS (`type` = 0x000A)

Report a core's last captured fault state (`core` is a processor number from MPINFO).
When a sandboxed operation (such as a faulting READMSR/WRITEMSR) raises a CPU
exception on a core, the device latches that core's full register state; GETREGS
reads it back. `captured` is 0 until the first fault on that core since boot (all
other fields are then 0). GETREGS only reads latched state and never runs code on
the target core, so it works even if the core is wedged.

An invalid/unreachable core replies with ERROR code 0x0006; if multi-processor
services are unavailable, ERROR code 0x0005.

Request `data`:

| Offset | Size | Field  | Description                             |
| -----: | ---- | ------ | --------------------------------------- |
|      0 | 4    | `core` | Target processor number, little-endian. |

Response `data` begins with the core, then the captured register block (27
unsigned 64-bit little-endian fields, in this fixed order):

| Offset | Size | Field        | Description                                     |
| -----: | ---- | ------------ | ----------------------------------------------- |
|      0 | 4    | `core`       | Processor number, little-endian.                |
|      4 | 8    | `captured`   | 1 if a fault has been captured, else 0.         |
|     12 | 8    | `vector`     | Exception vector (e.g. 13 = #GP, 14 = #PF).     |
|     20 | 8    | `error_code` | Exception error code, if the vector pushes one. |
|     28 | 8    | `rip`        | Faulting instruction pointer.                   |
|     36 | 8    | `rflags`     |                                                 |
|     44 | 8    | `rax`        |                                                 |
|     52 | 8    | `rbx`        |                                                 |
|     60 | 8    | `rcx`        |                                                 |
|     68 | 8    | `rdx`        |                                                 |
|     76 | 8    | `rsi`        |                                                 |
|     84 | 8    | `rdi`        |                                                 |
|     92 | 8    | `rbp`        |                                                 |
|    100 | 8    | `rsp`        | Stack pointer at the fault.                     |
|    108 | 8    | `r8`         |                                                 |
|    116 | 8    | `r9`         |                                                 |
|    124 | 8    | `r10`        |                                                 |
|    132 | 8    | `r11`        |                                                 |
|    140 | 8    | `r12`        |                                                 |
|    148 | 8    | `r13`        |                                                 |
|    156 | 8    | `r14`        |                                                 |
|    164 | 8    | `r15`        |                                                 |
|    172 | 8    | `cr0`        |                                                 |
|    180 | 8    | `cr2`        | Faulting linear address for #PF.                |
|    188 | 8    | `cr3`        |                                                 |
|    196 | 8    | `cr4`        |                                                 |
|    204 | 8    | `cs`         | Code segment selector at the fault.             |
|    212 | 8    | `ss`         | Stack segment selector at the fault.            |

The register block is the device's `FAULT_INFO` structure serialized verbatim;
its field order is kept in sync between `Src/Fault/Fault.h` and the host client.

### 3.12 EXECUTECODE (`type` = 0x000B)

Run a buffer of machine code on a chosen core (`core` is a processor number from
MPINFO), inside the per-core fault sandbox. The code in `code_buf` (a fully
uploaded buffer) is called through an assembly trampoline that saves every
register, so the code may clobber anything and a CPU exception is caught instead of
hanging the device. A caught fault is a normal response (`faulted` = 1 with the
register block), not an ERROR.

On entry the code receives a pointer to its exec-context in `RAX`. The exec-context
is a flat array of unsigned 64-bit fields: `code_addr`, `in_addr`, `in_len`,
`out_addr`, `out_len`, `scratch_addr`, `scratch_len`, `core_id`, `ret`, `rdtsc`,
`flags`, `routine_gate` (offsets 0, 8, 16, ...; `routine_gate` is at offset 88). In v1
`code_addr`, `out_addr`/`out_len` (the output buffer), `core_id` and `routine_gate` are
populated. The code returns a value in `RAX` (reported as `rax`) and may write bulk
output into the output buffer; `rdtsc` is the elapsed timestamp-counter delta across the
call. On a fault, `rax` and `rdtsc` are 0 and the register block carries the state
(also latched for GETREGS).

**Device routines.** While it runs, the code can call back into the device by id to use
capabilities it cannot perform itself. It reads the gate address from the exec-context
(`routine_gate`, offset 88) and calls it with `RAX` = routine id, `RCX` = exec-context,
`RDX` = arg1, `R8` = arg2; the result comes back in `RAX`, and an unknown id returns 0.
The id rides in `RAX` (outside the argument registers) and the gate otherwise follows
the MS x64 convention (it preserves RBX, RBP, RDI, RSI, RSP, R12-R15; RCX/RDX/R8/R9/
R10/R11 are volatile). A routine runs inside the run's fault sandbox, so a routine that
faults (e.g. a bad MSR index) aborts the whole run and is reported like any other fault.
Routine ids: `0x0001` timestamp `() -> rdtsc`, `0x0002` read MSR `(index) -> value`,
`0x0003` write MSR `(index, value) -> 0`.

**IBS routines (AMD Instruction-Based Sampling).** Routines `0x01xx` let the code sample a
micro-op precisely, the instrument for microcode reverse engineering: `0x0100`
IBS_SUPPORTED `() -> 1 if available else 0`, `0x0101` IBS_CLEAR `() -> 0` (disable,
invalidate, mask the IBS interrupt), `0x0102` IBS_SET_OFFSET `(offset) -> 0` (target the
op about `offset` dispatched ops after start), `0x0103` IBS_START `() -> 0` (enable op
sampling), `0x0104` IBS_STORE `(dest) -> bytes written` (if a sample is valid, write it
to `dest` and return its size, else return 0). The typical flow is clear, set-offset,
start, run the op(s) under test, then store. A stored sample is 7 raw little-endian 64-bit
MSRs: IBS_OP_CTL, IBS_OP_RIP, IBS_OP_DATA, IBS_OP_DATA2, IBS_OP_DATA3, IBS_DC_LIN_ADDR,
IBS_DC_PHYS_ADDR; the host decodes the fields (notably IbsOpVal, IbsOpMicrocode, and the
load/store detail). Op targeting is inherently approximate, so a real experiment runs the
sequence in a loop and adjusts the offset. IBS_CLEAR also zeroes every sample register
(IBS_OP_RIP, IBS_OP_DATA..DATA3, both data addresses and, when present, IBS_BR_TARGET),
so a register the next sample leaves unwritten reads 0 rather than stale data.

`0x0105` IBS_FEATURES `() -> flags` returns the IBS capability flags, CPUID
Fn8000_001B EAX (0 if the CPU is not AMD, lacks the leaf, or its IBSFFV bit is clear).
Since an unknown routine id also returns 0, a non-zero result tells the code both that
IBS is usable and that the device has the extended routines below.

`0x0106` IBS_STORE_EX `(dest, cap) -> bytes written` is IBS_STORE with every IBS op
register the CPU has. If a sample is valid and `cap` is at least the record size, it
writes this record to `dest` and returns its size (96 bytes in version 1), else it
returns 0. All fields are little-endian:

| Offset | Size | Field      | Meaning                                                    |
| -----: | ---: | ---------- | ---------------------------------------------------------- |
|      0 | 2    | `version`  | Record layout version (1).                                 |
|      2 | 2    | `size`     | Record size in bytes.                                      |
|      4 | 4    | `present`  | Bit *n* set: slot *n* holds data (the CPU has the register). |
|      8 | 8    | `features` | CPUID Fn8000_001B EAX (as IBS_FEATURES).                   |
|     16 | 80   | slots 0-9  | IBS_OP_CTL, IBS_OP_RIP, IBS_OP_DATA, IBS_OP_DATA2, IBS_OP_DATA3, IBS_DC_LIN_ADDR, IBS_DC_PHYS_ADDR, IBS_BR_TARGET, IBS_OP_DATA4, IBS_CTL (u64 each). |

Slots 0-6 and 9 are always present. IBS_BR_TARGET (slot 7) needs CPUID BrnTrgt and
IBS_OP_DATA4 (slot 8) needs CPUID IbsOpData4; a slot the CPU lacks reads 0 with its
`present` bit clear. `version` changes only for an incompatible layout; new slots are
appended and announced by a larger `size`, so a host decodes the slots it knows.

`out_buf` is cleared before the run and marked fully readable, so the output is read
back afterwards with BUFREAD, including any partial writes if the run faulted. It
must be a different buffer from `code_buf`.

`timeout_us` bounds a run on an AP (0 selects the device default); the device caps
it so a run cannot hold the control plane indefinitely. The run is dispatched to the
AP non-blocking and watchdogged by the control plane: if the AP does not return
within `timeout_us`, the device tries to recover it in place (an NMI the fault
sandbox unwinds) and replies with the outcome:

- **ERROR 0x0009**: the run timed out and the NMI recovered the core. It takes the
  next run normally.
- **ERROR 0x000A**: the core is **wedged**. From then on the device refuses every
  request for that core **and its SMT siblings** (same physical core: a wedge inside
  microcode stalls them too) with 0x000A (EXECUTECODE, READMSR, WRITEMSR, STEPSTART)
  without handing them any work, and MPINFO clears their `healthy` bit, until a
  reset. Hangs inside microcode typically end here. Handing work to such a core
  would hang the firmware's MP services, and the whole device with them.

A wedge inside microcode can also take the whole device down shortly after (the
reply may never arrive); a reset (or power cycle) restores stock microcode and
clears the wedge. Healthy runs complete well within a millisecond of returning,
so any `timeout_us` above a few milliseconds is safe. Targeting the BSP (not
recommended — it runs the control plane) is the one exception: that run is inline
and cannot be watchdogged.

`flags` is a bitmask:

|  Bit | Name | Meaning                                                             |
| ---: | ---- | ------------------------------------------------------------------- |
|    0 | STEP | Trace single-step: record a register snapshot for each instruction. |

Unknown flag bits are rejected (0x0003).

**Trace single-step (STEP).** The code is run one instruction at a time (RFLAGS.TF),
and a register record is written to `out_buf` for each step whose RIP lies inside the
code buffer; stepping stops when RIP leaves the code (its RET or a jump out), the
buffer fills, or a real fault occurs. In STEP mode `out_buf` holds the trace, so the
code is given no output buffer of its own (`out_addr` = 0). Read the trace back with
BUFREAD; it is `[u32 count][u32 record_size][records...]`, where each record is 18
unsigned 64-bit little-endian fields in this order: `rip`, `rflags`, then the 16 GPRs
`rax`, `rbx`, `rcx`, `rdx`, `rsi`, `rdi`, `rbp`, `rsp`, `r8`..`r15`. A record's `rip`
is the instruction pointer captured before that instruction executes.

**Software breakpoints.** A software breakpoint needs no flag: place an `int3` byte
(`0xCC`) in the code (for example by uploading it that way). Executing it raises
`#BP`, reported like any caught fault (`faulted` = 1, `vector` = 3) with the registers
at the breakpoint; the reported `rip` points just past the `0xCC` byte.

**Hardware breakpoints.** Up to 4 breakpoints can be loaded into the debug registers
(DR0-DR3/DR7) for the run by appending a list after the fixed request fields:
`[u8 count][count x (u64 addr, u8 rw, u8 len)]`. `rw` is 0 execute, 1 write, 3
read/write; `len` is 1/2/4/8 bytes (ignored for execute; align a data address to its
length). The device programs the registers on the target core for the run and clears
them after, so a breakpoint is scoped to that one run. A hit raises `#DB`, reported
like a caught fault (`faulted` = 1, `vector` = 1) with the registers, and `dr6` in the
response tells which breakpoint(s) fired (bits B0..B3 for DR0..DR3). An execute
breakpoint faults before the instruction runs (`rip` = the breakpoint); a data
breakpoint traps after the access (`rip` = the following instruction). Hardware
breakpoints cannot be combined with STEP.

`out_buf` is cleared before the run and marked fully readable, so the output (or the
STEP trace) is read back afterwards with BUFREAD, including any partial data if the
run faulted. It must be a different buffer from `code_buf`.

Errors: 0x0007 bad `code_buf`/`out_buf` index, 0x0008 `code_buf` not fully uploaded,
0x0003 bad parameter (e.g. `code_buf` == `out_buf`, an unknown `flags` bit, STEP with
hardware breakpoints, or a malformed breakpoint list), 0x0006 invalid/unreachable
core, 0x0005 the fault sandbox is unavailable on the core, 0x0009 the run exceeded
`timeout_us` and the core was recovered, 0x000A the core is wedged (see above).

Request `data` (the breakpoint list is optional; omit it for no hardware breakpoints):

| Offset | Size  | Field        | Description                                         |
| -----: | ----- | ------------ | --------------------------------------------------- |
|      0 | 4     | `core`       | Target processor number, little-endian.             |
|      4 | 2     | `code_buf`   | Buffer holding the code, little-endian.             |
|      6 | 2     | `out_buf`    | Output/trace buffer (cleared first), little-endian. |
|      8 | 4     | `timeout_us` | Run timeout in microseconds (0 = default).          |
|     12 | 4     | `flags`      | Flag bitmask (see above).                           |
|     16 | 1     | `bp_count`   | Hardware breakpoint count (0-4), optional.          |
|     17 | 10*N  | `bps`        | `bp_count` records of (u64 `addr`, u8 `rw`, u8 `len`). |

Response `data` (the register block is present only when `faulted` is 1):

| Offset | Size | Field     | Description                                                  |
| -----: | ---- | --------- | ------------------------------------------------------------ |
|      0 | 1    | `faulted` | 1 if the code raised a CPU exception, else 0.                |
|      1 | 1    | `vector`  | Fault vector when `faulted` (e.g. 6 = #UD, 3 = #BP, 1 = #DB), else 0. |
|      2 | 8    | `rdtsc`   | Elapsed TSC ticks across the run (0 on fault).               |
|     10 | 8    | `rax`     | The code's return value in RAX (0 on fault).                 |
|     18 | 8    | `dr6`     | Debug status; bits B0..B3 say which hardware breakpoint fired. |
|     26 | 216  | `regs`    | Captured `FAULT_INFO` register block, only if faulted.       |

The `regs` block has the same 27-field layout as the GETREGS response after its
leading `core` field (see 3.11). In STEP mode the trace length comes from the trace
buffer header, so a successful STEP run uses the normal (non-faulted) response.

### 3.13 STEPSTART (`type` = 0x000C)

Begin an interactive single-step session: run the code in `code_buf` on `core` (which must
be an application processor, not the BSP), paused at its first instruction. The core stays
suspended holding its context across requests; step it with STEPONE and end it with
STEPSTOP. Only one session exists at a time, and while it is active the other sandboxed
commands (READMSR, WRITEMSR, EXECUTECODE, another STEPSTART) are refused with ERROR 0x0005,
because the fault sandbox's recovery state is shared. The code is entered like EXECUTECODE
(context pointer in RAX, routine gate available); it may write to `out_buf`, read back with
BUFREAD. `out_buf` must differ from `code_buf`.

Errors: 0x0007 bad `code_buf`/`out_buf`, 0x0008 `code_buf` not ready, 0x0003 bad parameter
(e.g. `code_buf` == `out_buf`), 0x0006 invalid core or the BSP, 0x000A the core is wedged,
0x0005 a session is already active or the sandbox did not come up.

Request `data`:

| Offset | Size | Field      | Description                              |
| -----: | ---- | ---------- | ---------------------------------------- |
|      0 | 4    | `core`     | Target processor (an AP), little-endian. |
|      4 | 2    | `code_buf` | Buffer holding the code, little-endian.  |
|      6 | 2    | `out_buf`  | Output buffer (cleared), little-endian.  |

Response `data` is the current session state:

| Offset | Size | Field    | Description                                               |
| -----: | ---- | -------- | --------------------------------------------------------- |
|      0 | 4    | `status` | Session status (see below), little-endian.               |
|      4 | 8    | `steps`  | Instructions stepped so far, little-endian.              |
|     12 | 8    | `ret`    | Code return value once `status` is DONE_RET.             |
|     20 | 216  | `regs`   | `FAULT_INFO` registers at the pause (or at a fault).     |

`status` values: 0 starting, 1 running, 2 paused, 3 done-returned, 4 done-faulted, 5
done-stopped, 6 sandbox-unavailable. After STEPSTART the status is normally paused.

### 3.14 STEPONE (`type` = 0x000D)

Run a batch of instructions on the paused session, then pause again. `budget` is the number
of instructions to run (0 is treated as 1); stepping is always one instruction at a time, so
a long batch is still interruptible by STEPSTOP between batches. If the code returns or
faults within the batch, the status becomes DONE_RET / DONE_FAULT instead of paused.

Requires an active session (else ERROR 0x0005).

Request `data`:

| Offset | Size | Field    | Description                                 |
| -----: | ---- | -------- | ------------------------------------------- |
|      0 | 8    | `budget` | Instructions to run this batch, little-endian. |

Response `data` is the session state, same layout as STEPSTART.

### 3.15 STEPSTOP (`type` = 0x000E)

End the interactive session: abort the run if it is still going and reclaim the core. Always
safe to call. Response `data` is a u32 `result`: 0 on a clean teardown, nonzero if the core
could not be reclaimed (a hung instruction; recover with an out-of-band power cycle).

| Offset | Size | Field    | Description                           |
| -----: | ---- | -------- | ------------------------------------- |
|      0 | 4    | `result` | 0 = stopped cleanly, else nonzero.    |

### 3.16 MEMMAP (`type` = 0x000F)

Dump the UEFI memory map (the firmware's `GetMemoryMap`). Request `data` is empty.
Used to locate the reserved regions the firmware carves near the top of DRAM.

Response `data`:

| Offset | Size | Field      | Description                                            |
| -----: | ---- | ---------- | ------------------------------------------------------ |
|      0 | 4    | `total`    | Total descriptor count in the firmware's map.          |
|      4 | 4    | `returned` | Descriptors in this response (capped to one frame).    |
|      8 | ...  | records    | `returned` records, 32 bytes each (below).             |

Each record:

| Offset | Size | Field           | Description                                      |
| -----: | ---- | --------------- | ------------------------------------------------ |
|      0 | 4    | `type`          | EFI_MEMORY_TYPE (e.g. 0 reserved, 7 conventional).|
|      4 | 4    | `reserved`      | 0.                                               |
|      8 | 8    | `physical_start`| Region base physical address.                    |
|     16 | 8    | `number_of_pages`| Size in 4 KiB pages.                            |
|     24 | 8    | `attribute`     | EFI_MEMORY_* attribute bitmask.                  |

`returned` < `total` means the map did not fit one frame (it did not, in practice,
for the target boards). A failed firmware call replies with ERROR code 0x0005.
