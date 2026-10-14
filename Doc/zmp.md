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

An unknown `type` closes the connection.

### 3.1 PING (`type` = 0x0000)

The response repeats the request: same `type`, same `data`.
