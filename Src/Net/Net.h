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

/// The IPv4 configuration acquired for a network interface.
typedef struct {
  EFI_IPv4_ADDRESS    Address;
  EFI_IPv4_ADDRESS    SubnetMask;
} NET_IPV4_CONFIG;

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

/**
  Switch the first network interface to the DHCP policy and wait until it has
  acquired an IPv4 address (or the timeout elapses).

  @param[out]  Config     On success, the acquired address and subnet mask.
  @param[in]   TimeoutMs  How long to wait for a lease, in milliseconds.

  @retval EFI_SUCCESS    An address was acquired and returned in Config.
  @retval EFI_NOT_FOUND  No UEFI IPv4 network stack is present.
  @retval EFI_TIMEOUT    The stack is present but no DHCP lease arrived in time.
  @retval other          A protocol call failed.
**/
EFI_STATUS
NetAcquireIpv4ViaDhcp (
  OUT NET_IPV4_CONFIG  *Config,
  IN  UINTN            TimeoutMs
  );

#endif // ZENOS_NET_H_
