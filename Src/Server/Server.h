/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_SERVER_H_
#define ZENOS_SERVER_H_

#include <Uefi.h>

//
// Public facade for the Server group: the ZMP TCP server.
//

/**
  Run the ZMP TCP server: listen on Port, accept client connections, and echo
  back each u32-length-prefixed frame received (until the peer closes). Blocking;
  returns only on a fatal listener error.

  @param[in]  Port  TCP port to listen on.

  @retval EFI_NOT_FOUND  No TCP4 service binding is available (no network stack).
  @retval other          A listener setup or accept call failed.
**/
EFI_STATUS
ServerRun (
  IN UINT16  Port
  );

#endif // ZENOS_SERVER_H_
