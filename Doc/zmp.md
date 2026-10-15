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

| Offset | Size  | Field    | Description                                    |
| -----: | ----- | -------- | ---------------------------------------------- |
|      0 | 2     | `buffer` | Buffer index, little-endian.                   |
|      2 | 4     | `len`    | Bytes returned, little-endian (<= requested).  |
|      6 | `len` | `data`   | The buffer bytes starting at `offset`.         |

### 3.9 READMSR (`type` = 0x0008)

Read a Model-Specific Register on a chosen core (`core` is a processor number from MPINFO).
It runs under the fault sandbox:
  - A faulting read replies with ERROR code 0x0004
  - An invalid/unreachable core replies with 0x0006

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
On success the response `data` is empty.

Request `data`:

| Offset | Size | Field   | Description                                       |
| -----: | ---- | ------- | ------------------------------------------------- |
|      0 | 4    | `core`  | Target processor number, little-endian.           |
|      4 | 4    | `index` | MSR index (ECX), unsigned little-endian.          |
|      8 | 8    | `value` | Value to write (EDX:EAX), unsigned little-endian. |

Response `data` is empty (`type` = 0x0009 with no payload).
