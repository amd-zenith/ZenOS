/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_NET_H_
#define ZENOS_NET_H_

#include <Uefi.h>

//
// Public facade for the Net group.
//

/**
  Report whether the UEFI IPv4 network stack is available.

  The stack (and thus any networking protocol) only exists when the platform
  firmware has its "Network Stack" option enabled; on many consumer boards it is
  disabled by default, in which case this returns FALSE.

  @retval TRUE   The UEFI IPv4 network stack is present.
  @retval FALSE  No network stack was found.
**/
BOOLEAN
NetIsAvailable (
  VOID
  );

#endif // ZENOS_NET_H_
