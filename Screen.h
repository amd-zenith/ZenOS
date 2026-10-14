/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_SCREEN_H_
#define ZENOS_SCREEN_H_

#include <Uefi.h>

/**
  Switch the active text console to its largest available mode and clear it.
**/
VOID
ScreenInit (
  VOID
  );

#endif // ZENOS_SCREEN_H_
