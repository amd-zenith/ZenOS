/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/UefiLib.h>

#include "Banner.h"

STATIC CONST CHAR16  *mBanner[] = {
  L"  ______           ____   _____ ",
  L" |___  /          / __ \\ / ____|",
  L"    / / ___ _ __ | |  | | (___  ",
  L"   / / / _ \\ '_ \\| |  | |\\___ \\ ",
  L"  / /_|  __/ | | | |__| |____) |",
  L" /_____\\___|_| |_|\\____/|_____/ ",
};

VOID
PrintBanner (
  VOID
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mBanner); Index++) {
    Print (L"%s\r\n", mBanner[Index]);
  }

  Print (L"\r\n");
}
