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

| Offset | Size | Field  | Description                             |
| -----: | ---- | ------ | --------------------------------------- |
|      0 | 2    | `type` | Message type, unsigned little-endian.   |
|      2 | ...  | `data` | Message-specific payload.               |

A bad or unknown message returns an ERROR (§3.1).

### 3.1 ERROR (`type` = 0x0000)

Sent by the device when a request cannot be handled.
`data` is a u16 little-endian error code:

| Code   | Meaning                                          |
| ------ | ------------------------------------------------ |
| 0x0001 | Unknown message type.                            |
| 0x0002 | Bad request (frame too short to contain a type). |

### 3.2 PING (`type` = 0x0001)

The response repeats the request: same `type`, same `data`.

### 3.3 OSINFO (`type` = 0x0002)

Request `data` is empty. The response `data` is a fixed binary structure
(multi-byte fields little-endian). Offsets are within `data`, after the `type`:

| Offset | Size | Field         | Description                      |
| -----: | ---- | ------------- | -------------------------------- |
|      0 | 1    | `zmp_version` | ZMP protocol version.            |
|      1 | 1    | `ver_major`   | ZenOS version, major.            |
|      2 | 1    | `ver_minor`   | ZenOS version, minor.            |
|      3 | 1    | `ver_patch`   | ZenOS version, patch.            |
|      4 | 2    | `build_year`  | Build year (e.g. 2026).          |
|      6 | 1    | `build_month` | Build month (1-12).              |
|      7 | 1    | `build_day`   | Build day (1-31).                |

### 3.4 CPUID (`type` = 0x0003)

Request `data` is empty. The response `data` is a fixed binary structure
(multi-byte fields little-endian). Offsets are within `data`, after the `type`:

| Offset | Size | Field       | Description                                          |
| -----: | ---- | ----------- | ---------------------------------------------------- |
|      0 | 12   | `vendor`    | CPUID leaf 0 vendor string (e.g. `AuthenticAMD`), not NUL-terminated. |
|     12 | 4    | `signature` | CPUID leaf 1 EAX (encodes family/model/stepping).    |
|     16 | 2    | `family`    | Effective CPU family.                                |
|     18 | 1    | `model`     | Effective CPU model.                                 |
|     19 | 1    | `stepping`  | CPU stepping.                                        |
