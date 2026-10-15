/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_BUFFER_H_
#define ZENOS_BUFFER_H_

#include <Uefi.h>

//
// Public facade for the Buffer group: a small pool of fixed, page-aligned byte
// buffers the host uploads blobs into (microcode, machine code, ...) and that
// other commands later consume by index. Page alignment serves both the
// microcode loader (alignment) and executable code. Filling a buffer can be done
// in one shot or in ordered chunks; it becomes Ready when all bytes have arrived.
//

#define BUFFER_COUNT  8
#define BUFFER_SIZE   (16 * 1024)   // 16 KiB: large enough for a Zen5 patch

typedef enum {
  BufferEmpty   = 0,   ///< no data
  BufferFilling = 1,   ///< partially received (chunked upload in progress)
  BufferReady   = 2    ///< complete; Crc valid
} BUFFER_STATE;

/**
  Write Len bytes of a blob into buffer Index at Offset.

  Offset 0 starts (or restarts) an upload of Total bytes; subsequent chunks must
  be in order (Offset == bytes received so far) with the same Total. The buffer
  becomes Ready, with a CRC32 computed over its contents, once Total bytes arrive.

  @retval EFI_SUCCESS            The chunk was stored.
  @retval EFI_NOT_FOUND          Index is out of range.
  @retval EFI_BAD_BUFFER_SIZE    Total/Offset/Len are invalid or out of order.
  @retval EFI_OUT_OF_RESOURCES   The buffer could not be allocated.
**/
EFI_STATUS
BufferUpload (
  IN UINTN        Index,
  IN UINT32       Offset,
  IN UINT32       Total,
  IN CONST UINT8  *Data,
  IN UINTN        Len
  );

/**
  Report a buffer's state. Any out parameter may be NULL.

  @retval EFI_SUCCESS    Reported.
  @retval EFI_NOT_FOUND  Index is out of range.
**/
EFI_STATUS
BufferQuery (
  IN  UINTN         Index,
  OUT BUFFER_STATE  *State    OPTIONAL,
  OUT UINT32        *Received OPTIONAL,
  OUT UINT32        *Total    OPTIONAL,
  OUT UINT32        *Crc      OPTIONAL,
  OUT UINT64        *Address  OPTIONAL
  );

/**
  Borrow a completed buffer's bytes. The pointer is valid until the next upload to
  that buffer.

  @retval EFI_SUCCESS    *Data/*Len set to the buffer contents.
  @retval EFI_NOT_FOUND  Index is out of range.
  @retval EFI_NOT_READY  The buffer is not complete.
**/
EFI_STATUS
BufferGet (
  IN  UINTN        Index,
  OUT CONST UINT8  **Data,
  OUT UINTN        *Len
  );

/**
  Borrow a buffer's stored bytes regardless of completion (for reading back, incl.
  a partially filled buffer). *Data is the buffer base (NULL if never allocated) and
  *Received is how many bytes are stored. The pointer is valid until the next upload.

  @retval EFI_SUCCESS    *Data/*Received set.
  @retval EFI_NOT_FOUND  Index is out of range.
**/
EFI_STATUS
BufferContents (
  IN  UINTN        Index,
  OUT CONST UINT8  **Data,
  OUT UINT32       *Received
  );

#endif // ZENOS_BUFFER_H_
