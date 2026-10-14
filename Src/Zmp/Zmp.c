/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>

#include "Zmp.h"

#define ZMP_MSG_TYPE_SIZE  2       // u16 little-endian message type

//
// Message types.
//
#define ZMP_MSG_ERROR  0x0000      // device -> host: a request could not be handled
#define ZMP_MSG_PING   0x0001      // echo: response repeats the request

//
// ERROR codes (the data of an ERROR message, u16 little-endian).
//
#define ZMP_ERR_UNKNOWN_TYPE  0x0001
#define ZMP_ERR_BAD_REQUEST   0x0002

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
    return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_BAD_REQUEST);
  }

  Type = (UINT16)(InFrame[0] | (InFrame[1] << 8));

  switch (Type) {
    case ZMP_MSG_PING:
      //
      // Echo: the response is the same message (type + data).
      //
      if (InLen > OutCapacity) {
        return EFI_BUFFER_TOO_SMALL;
      }

      CopyMem (OutFrame, InFrame, InLen);
      *OutLen = InLen;
      return EFI_SUCCESS;

    default:
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNKNOWN_TYPE);
  }
}
