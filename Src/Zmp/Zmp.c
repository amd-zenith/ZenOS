/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>

#include "Zmp.h"
#include "Console/Console.h"

#define ZMP_MSG_TYPE_SIZE  2       // u16 little-endian message type

//
// Message types.
//
#define ZMP_MSG_ERROR      0x0000  // device -> host: a request could not be handled
#define ZMP_MSG_PING       0x0001  // echo: response repeats the request
#define ZMP_MSG_GETOSINFO  0x0002  // host -> device: report ZenOS information

//
// ERROR codes (the data of an ERROR message, u16 little-endian).
//
#define ZMP_ERR_UNKNOWN_TYPE  0x0001
#define ZMP_ERR_BAD_REQUEST   0x0002

//
// Version info reported by GETOSINFO.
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
// Build a GETOSINFO response: [type][zmp_version u8][major u8][minor u8]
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

  OutFrame[0] = (UINT8)(ZMP_MSG_GETOSINFO & 0xFF);
  OutFrame[1] = (UINT8)(ZMP_MSG_GETOSINFO >> 8);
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

    case ZMP_MSG_GETOSINFO:
      ConsolePrint (L"ZMP: GETOSINFO\n");
      return BuildOsInfo (OutFrame, OutCapacity, OutLen);

    default:
      ConsolePrint (L"ZMP: unknown command 0x%04x\n", (UINT32)Type);
      return BuildError (OutFrame, OutCapacity, OutLen, ZMP_ERR_UNKNOWN_TYPE);
  }
}
