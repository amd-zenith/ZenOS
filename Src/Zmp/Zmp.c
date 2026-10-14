/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>

#include "Zmp.h"

#define ZMP_MSG_TYPE_SIZE  2       // u16 little-endian message type
#define ZMP_MSG_PING       0x0000  // echo: response repeats the request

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
    return EFI_INVALID_PARAMETER;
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
      return EFI_UNSUPPORTED;
  }
}
