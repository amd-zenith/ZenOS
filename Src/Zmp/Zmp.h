/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_ZMP_H_
#define ZENOS_ZMP_H_

#include <Uefi.h>

//
// Public facade for the Zmp group: ZMP message dispatch.
//
// A frame's bytes are a message: a u16 little-endian type followed by
// message-specific data. Responses are messages too.
//

/**
  Dispatch one received message and produce a response message.

  @param[in]   InFrame      The received message bytes (type + data).
  @param[in]   InLen        Length of InFrame.
  @param[out]  OutFrame     Buffer to hold the response message.
  @param[in]   OutCapacity  Size of OutFrame in bytes.
  @param[out]  OutLen       On success, the response length in bytes.

  A bad or unknown request yields an ERROR response message (type 0x0000), not an
  error status, so the connection can stay open.

  @retval EFI_SUCCESS            A response was produced (a command reply or an
                                 ERROR message) in OutFrame / OutLen.
  @retval EFI_BUFFER_TOO_SMALL   The response does not fit in OutFrame.
**/
EFI_STATUS
ZmpDispatch (
  IN  CONST UINT8  *InFrame,
  IN  UINTN        InLen,
  OUT UINT8        *OutFrame,
  IN  UINTN        OutCapacity,
  OUT UINTN        *OutLen
  );

#endif // ZENOS_ZMP_H_
