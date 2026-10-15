/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Buffer.h"

typedef struct {
  UINT8           *Data;      // page-aligned, allocated on first use (NULL until then)
  UINT32          Total;      // expected size of the current upload
  UINT32          Received;   // bytes stored so far
  UINT32          Crc;        // CRC32 of the contents when Ready
  BUFFER_STATE    State;
} BUFFER;

STATIC BUFFER  mBuffers[BUFFER_COUNT];

EFI_STATUS
BufferUpload (
  IN UINTN        Index,
  IN UINT32       Offset,
  IN UINT32       Total,
  IN CONST UINT8  *Data,
  IN UINTN        Len
  )
{
  BUFFER  *B;

  if (Index >= BUFFER_COUNT) {
    return EFI_NOT_FOUND;
  }

  if ((Total == 0) || (Total > BUFFER_SIZE)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Len == 0) || (Offset > Total) || (Len > (UINTN)(Total - Offset))) {
    return EFI_BAD_BUFFER_SIZE;
  }

  B = &mBuffers[Index];

  if (B->Data == NULL) {
    B->Data = AllocatePages (EFI_SIZE_TO_PAGES (BUFFER_SIZE));
    if (B->Data == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
  }

  if (Offset == 0) {
    //
    // Start (or restart) an upload.
    //
    B->Total    = Total;
    B->Received = 0;
    B->Crc      = 0;
    B->State    = BufferFilling;
  } else {
    //
    // Continuation: must be the next in-order chunk of the same upload.
    //
    if ((B->State != BufferFilling) || (Offset != B->Received) || (Total != B->Total)) {
      return EFI_BAD_BUFFER_SIZE;
    }
  }

  CopyMem (B->Data + Offset, Data, Len);
  B->Received = Offset + (UINT32)Len;

  if (B->Received == B->Total) {
    gBS->CalculateCrc32 (B->Data, B->Total, &B->Crc);
    B->State = BufferReady;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
BufferQuery (
  IN  UINTN         Index,
  OUT BUFFER_STATE  *State    OPTIONAL,
  OUT UINT32        *Received OPTIONAL,
  OUT UINT32        *Total    OPTIONAL,
  OUT UINT32        *Crc      OPTIONAL,
  OUT UINT64        *Address  OPTIONAL
  )
{
  BUFFER  *B;

  if (Index >= BUFFER_COUNT) {
    return EFI_NOT_FOUND;
  }

  B = &mBuffers[Index];
  if (State != NULL) {
    *State = B->State;
  }

  if (Received != NULL) {
    *Received = B->Received;
  }

  if (Total != NULL) {
    *Total = B->Total;
  }

  if (Crc != NULL) {
    *Crc = B->Crc;
  }

  if (Address != NULL) {
    //
    // The buffer's address, 0 until allocated. UEFI identity-maps memory, so this
    // is also the physical address callers pass to e.g. the microcode loader MSR.
    //
    *Address = (UINT64)(UINTN)B->Data;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
BufferGet (
  IN  UINTN        Index,
  OUT CONST UINT8  **Data,
  OUT UINTN        *Len
  )
{
  BUFFER  *B;

  if (Index >= BUFFER_COUNT) {
    return EFI_NOT_FOUND;
  }

  B = &mBuffers[Index];
  if (B->State != BufferReady) {
    return EFI_NOT_READY;
  }

  if (Data != NULL) {
    *Data = B->Data;
  }

  if (Len != NULL) {
    *Len = B->Received;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
BufferPrepareOutput (
  IN  UINTN   Index,
  OUT UINT64  *Address,
  OUT UINT32  *Capacity OPTIONAL
  )
{
  BUFFER  *B;

  if (Index >= BUFFER_COUNT) {
    return EFI_NOT_FOUND;
  }

  B = &mBuffers[Index];

  if (B->Data == NULL) {
    B->Data = AllocatePages (EFI_SIZE_TO_PAGES (BUFFER_SIZE));
    if (B->Data == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
  }

  //
  // Start from a clean, fully readable buffer. The consumer (uploaded code) writes
  // into this memory by address; marking it Ready with length = capacity lets the
  // host BUFREAD the result, including any partial writes if the run faults.
  //
  ZeroMem (B->Data, BUFFER_SIZE);
  B->Total    = BUFFER_SIZE;
  B->Received = BUFFER_SIZE;
  B->Crc      = 0;
  B->State    = BufferReady;

  *Address = (UINT64)(UINTN)B->Data;
  if (Capacity != NULL) {
    *Capacity = BUFFER_SIZE;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
BufferContents (
  IN  UINTN        Index,
  OUT CONST UINT8  **Data,
  OUT UINT32       *Received
  )
{
  BUFFER  *B;

  if (Index >= BUFFER_COUNT) {
    return EFI_NOT_FOUND;
  }

  B = &mBuffers[Index];
  if (Data != NULL) {
    *Data = B->Data;
  }

  if (Received != NULL) {
    *Received = B->Received;
  }

  return EFI_SUCCESS;
}
