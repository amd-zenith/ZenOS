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

The device accepts frames up to 4096 bytes.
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

| Code   | Meaning                                                     |
| ------ | ----------------------------------------------------------- |
| 0x0001 | Unknown message type.                                       |
| 0x0002 | Bad request (frame malformed or wrong length).              |
| 0x0003 | MSR access faulted (a CPU exception, e.g. #GP, was caught). |
| 0x0004 | A required service/protocol is unavailable.                 |
| 0x0005 | The target core is invalid or unreachable.                  |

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
|      8 | 4    | `flags`   | Status bits: bit0 BSP, bit1 enabled, bit2 healthy. |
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

### 3.6 READMSR (`type` = 0x0005)

Read a Model-Specific Register on a chosen core (`core` is a processor number from MPINFO).
It runs under the fault sandbox:
  - A faulting write replies with ERROR code 0x0003
  - An invalid/unreachable core replies with 0x0005

Request `data`:

| Offset | Size | Field   | Description                              |
| -----: | ---- | ------- | ---------------------------------------- |
|      0 | 4    | `core`  | Target processor number, little-endian.  |
|      4 | 4    | `index` | MSR index (ECX), unsigned little-endian. |

Response `data`:

| Offset | Size | Field   | Description                                  |
| -----: | ---- | ------- | -------------------------------------------- |
|      0 | 8    | `value` | MSR value (EDX:EAX), unsigned little-endian. |

### 3.7 WRITEMSR (`type` = 0x0006)

Write a Model-Specific Register on a chosen core (`core` is a processor number from MPINFO).
It runs under the fault sandbox:
  - A faulting write replies with ERROR code 0x0003
  - An invalid/unreachable core replies with 0x0005
On success the response `data` is empty.

Request `data`:

| Offset | Size | Field   | Description                                       |
| -----: | ---- | ------- | ------------------------------------------------- |
|      0 | 4    | `core`  | Target processor number, little-endian.           |
|      4 | 4    | `index` | MSR index (ECX), unsigned little-endian.          |
|      8 | 8    | `value` | Value to write (EDX:EAX), unsigned little-endian. |

Response `data` is empty (`type` = 0x0006 with no payload).

### 3.8 APPLYUCODE (`type` = 0x0007)

Apply an AMD microcode patch on a chosen core (`core` is a processor number from
MPINFO §3.4). The device copies the blob into a page-aligned buffer and, on the
target core under the fault sandbox, writes its address to the AMD patch-loader MSR
and reads the patch level (`RDMSR 0x8B`) before and after. The CPU validates the
patch itself; a non-matching or rejected patch leaves the level unchanged
(`new_rev == old_rev`) without faulting. The patch must fit in one frame (§2).

Errors: 0x0005 invalid/unreachable core, 0x0003 the load faulted, 0x0004 the
sandbox could not be armed on that core, 0x0002 the request carried no patch bytes.

Request `data`:

| Offset | Size | Field   | Description                              |
| -----: | ------ | ------- | ---------------------------------------- |
|      0 | 4      | `core`  | Target processor number, little-endian.  |
|      4 | *rest* | `patch` | Raw AMD microcode patch blob (header + data). |

Response `data`:

| Offset | Size | Field     | Description                                     |
| -----: | ---- | --------- | ----------------------------------------------- |
|      0 | 8    | `old_rev` | Patch level before the load, little-endian.     |
|      8 | 8    | `new_rev` | Patch level after the load, little-endian.      |
