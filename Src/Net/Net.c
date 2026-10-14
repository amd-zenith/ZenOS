/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/Ip4Config2.h>

#include "Net.h"

BOOLEAN
NetIsAvailable (
  VOID
  )
{
  VOID  *Interface;

  //
  // The IPv4 Config II protocol is produced by Ip4Dxe on every NIC the UEFI
  // network stack bound to. If it can be located, the stack is up; if the
  // firmware "Network Stack" option is disabled, no instance exists.
  //
  return (BOOLEAN)!EFI_ERROR (
                     gBS->LocateProtocol (&gEfiIp4Config2ProtocolGuid, NULL, &Interface)
                     );
}
