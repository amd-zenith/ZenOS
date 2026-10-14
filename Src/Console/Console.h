/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_CONSOLE_H_
#define ZENOS_CONSOLE_H_

#include <Uefi.h>

//
// Public facade for the Console group: text output, keyboard input and simple
// prompts. This is the only Console header other modules include; Screen/Banner
// and the rest are internal implementation details.
//

/**
  Initialize the console: select the largest text mode, clear it, and show the
  ZenOS banner.
**/
VOID
ConsoleInit (
  VOID
  );

/**
  Print a formatted Unicode string to the console (same semantics as the EDK2
  UefiLib Print).

  @param[in]  Format  A null-terminated Unicode format string.
**/
VOID
EFIAPI
ConsolePrint (
  IN CONST CHAR16  *Format,
  ...
  );

/**
  Discard buffered input, then block until a key is pressed.

  @return  The key that was read.
**/
EFI_INPUT_KEY
ConsoleReadKey (
  VOID
  );

/**
  Print "Press any key to continue..." and wait for a keypress.
**/
VOID
ConsolePressAnyKey (
  VOID
  );

/**
  Print Prompt, wait for a keypress, and report whether it was Enter.

  @param[in]  Prompt  The message to display.

  @retval TRUE   The user pressed Enter (Return).
  @retval FALSE  The user pressed any other key.
**/
BOOLEAN
ConsoleConfirm (
  IN CONST CHAR16  *Prompt
  );

#endif // ZENOS_CONSOLE_H_
