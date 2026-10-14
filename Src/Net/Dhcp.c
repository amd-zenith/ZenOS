/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/Ip4Config2.h>

#include "Net.h"

#define DHCP_POLL_INTERVAL_MS  100

STATIC
BOOLEAN
IsZeroAddress (
  IN CONST EFI_IPv4_ADDRESS  *Address
  )
{
  return (BOOLEAN)((Address->Addr[0] | Address->Addr[1] |
                    Address->Addr[2] | Address->Addr[3]) == 0);
}

/**
  Try once to read the interface info and, if it already carries a station
  address, copy it out. Uses the two-call GetData size/data pattern.

  @retval EFI_SUCCESS    An address was present and copied to Config.
  @retval EFI_NOT_READY  No address yet (DHCP still in progress).
  @retval other          A protocol/allocation error.
**/
STATIC
EFI_STATUS
TryReadAddress (
  IN  EFI_IP4_CONFIG2_PROTOCOL  *Ip4Config2,
  OUT NET_IPV4_CONFIG           *Config
  )
{
  EFI_STATUS                      Status;
  EFI_IP4_CONFIG2_INTERFACE_INFO  *Info;
  UINTN                           InfoSize;

  InfoSize = 0;
  Status   = Ip4Config2->GetData (
                           Ip4Config2,
                           Ip4Config2DataTypeInterfaceInfo,
                           &InfoSize,
                           NULL
                           );
  if (Status != EFI_BUFFER_TOO_SMALL) {
    //
    // EFI_NOT_READY means the async config is still running; anything else is a
    // real error. Normalise both to "no address yet" vs. the error.
    //
    return (Status == EFI_NOT_READY) ? EFI_NOT_READY : Status;
  }

  Info = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = Ip4Config2->GetData (
                         Ip4Config2,
                         Ip4Config2DataTypeInterfaceInfo,
                         &InfoSize,
                         Info
                         );
  if (!EFI_ERROR (Status) && !IsZeroAddress (&Info->StationAddress)) {
    CopyMem (&Config->Address, &Info->StationAddress, sizeof (EFI_IPv4_ADDRESS));
    CopyMem (&Config->SubnetMask, &Info->SubnetMask, sizeof (EFI_IPv4_ADDRESS));
  } else if (!EFI_ERROR (Status)) {
    Status = EFI_NOT_READY;
  }

  FreePool (Info);
  return Status;
}

EFI_STATUS
EFIAPI
NetAcquireIpv4ViaDhcp (
  OUT NET_IPV4_CONFIG  *Config,
  IN  UINTN            TimeoutMs
  )
{
  EFI_STATUS                Status;
  EFI_HANDLE                *Handles;
  UINTN                     HandleCount;
  EFI_IP4_CONFIG2_PROTOCOL  *Ip4Config2;
  EFI_IP4_CONFIG2_POLICY    Policy;
  UINTN                     Elapsed;

  if (Config == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (Config, sizeof (*Config));

  //
  // Locate the IPv4 Config II protocol on the first network interface. It is
  // produced by Ip4Dxe on each NIC the UEFI network stack bound to.
  //
  // IMPORTANT: if the firmware "Network Stack" option is disabled (the default on
  // many consumer boards, e.g. the MSI B450 DUT), the whole UEFI network stack
  // (SNP/MNP/ARP/IP4/DHCP4/TCP DXE + NIC driver) is never dispatched, so there is
  // NO handle carrying this protocol and LocateHandleBuffer returns an error /
  // zero handles. We surface that distinctly as EFI_NOT_FOUND (vs. EFI_TIMEOUT for
  // a present-but-unleased stack) so the OS can tell the user to enable the
  // setting in BIOS setup and reboot, instead of silently failing.
  //
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiIp4Config2ProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status) || (HandleCount == 0)) {
    return EFI_NOT_FOUND;
  }

  Status = gBS->HandleProtocol (
                  Handles[0],
                  &gEfiIp4Config2ProtocolGuid,
                  (VOID **)&Ip4Config2
                  );
  FreePool (Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Switch the interface to the DHCP policy. This starts address acquisition
  // asynchronously (the lease arrives later, via the interface info).
  //
  Policy = Ip4Config2PolicyDhcp;
  Status = Ip4Config2->SetData (
                         Ip4Config2,
                         Ip4Config2DataTypePolicy,
                         sizeof (Policy),
                         &Policy
                         );
  if (EFI_ERROR (Status) && (Status != EFI_NOT_READY)) {
    return Status;
  }

  //
  // Poll the interface info until a station address appears or we time out.
  // DHCP runs on the network timer event, which keeps firing while we Stall.
  //
  for (Elapsed = 0; Elapsed < TimeoutMs; Elapsed += DHCP_POLL_INTERVAL_MS) {
    Status = TryReadAddress (Ip4Config2, Config);
    if (Status != EFI_NOT_READY) {
      return Status; // success or a hard error
    }

    gBS->Stall (DHCP_POLL_INTERVAL_MS * 1000);
  }

  return EFI_TIMEOUT;
}
