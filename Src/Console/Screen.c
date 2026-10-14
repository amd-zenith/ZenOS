/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Screen.h"

VOID
ScreenInit (
  VOID
  )
{
  EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL  *Con = gST->ConOut;
  UINTN                            Mode;
  UINTN                            Cols;
  UINTN                            Rows;
  UINTN                            BestMode;
  UINTN                            BestArea;

  // Select the largest available text mode (most columns x rows), then clear.
  BestMode = (UINTN)Con->Mode->Mode;
  BestArea = 0;
  for (Mode = 0; Mode < (UINTN)Con->Mode->MaxMode; Mode++) {
    if (!EFI_ERROR (Con->QueryMode (Con, Mode, &Cols, &Rows)) && ((Cols * Rows) > BestArea)) {
      BestArea = Cols * Rows;
      BestMode = Mode;
    }
  }

  Con->SetMode (Con, BestMode);
  Con->ClearScreen (Con);
}
