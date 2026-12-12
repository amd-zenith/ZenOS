/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Console.h"
#include "Banner.h"
#include "Screen.h"

#define CONSOLE_PRINT_BUFFER_CHARS  256

VOID
ConsoleInit (
  VOID
  )
{
  ScreenInit ();
  PrintBanner ();
}

VOID
EFIAPI
ConsolePrint (
  IN CONST CHAR16  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR16   Buffer[CONSOLE_PRINT_BUFFER_CHARS];

  VA_START (Marker, Format);
  UnicodeVSPrint (Buffer, sizeof (Buffer), Format, Marker);
  VA_END (Marker);

  gST->ConOut->OutputString (gST->ConOut, Buffer);
}

EFI_INPUT_KEY
ConsoleReadKey (
  VOID
  )
{
  EFI_INPUT_KEY  Key;
  UINTN          Index;

  // Drop any stale keystroke so we wait for a genuinely fresh press.
  gST->ConIn->Reset (gST->ConIn, FALSE);
  gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &Index);
  gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
  return Key;
}

VOID
ConsolePressAnyKey (
  VOID
  )
{
  ConsolePrint (L"Press any key to continue...\n");
  ConsoleReadKey ();
}

BOOLEAN
ConsoleConfirm (
  IN CONST CHAR16  *Prompt
  )
{
  EFI_INPUT_KEY  Key;

  ConsolePrint (L"%s\n", Prompt);
  Key = ConsoleReadKey ();
  return (BOOLEAN)((Key.UnicodeChar == L'\r') || (Key.UnicodeChar == L'\n'));
}
