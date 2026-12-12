/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>

#include "Console/Console.h"
#include "Fault/Fault.h"
#include "Firmware/Firmware.h"
#include "Net/Net.h"
#include "Server/Server.h"

#define ZMP_TCP_PORT  23117

//
// The UEFI network stack is missing (the firmware "Network Stack" option is
// disabled). Show a prominent error with instructions, offer to reboot straight
// into firmware setup, and otherwise halt. This function never returns.
//
STATIC
VOID
HandleNetworkUnavailable (
  VOID
  )
{
  ConsolePrint (L"\n");
  ConsolePrint (L"================================================================\n");
  ConsolePrint (L"            !!  UEFI NETWORK STACK NOT AVAILABLE  !!            \n");
  ConsolePrint (L"================================================================\n\n");
  ConsolePrint (L"ZenOS requires the UEFI network stack, which is disabled in this\n");
  ConsolePrint (L"machine's firmware. To enable it:\n\n");
  ConsolePrint (L"    1. Enter the firmware setup (BIOS).\n");
  ConsolePrint (L"    2. Settings -> Advanced -> Network Stack -> Enabled.\n");
  ConsolePrint (L"    3. Save changes and reboot.\n\n");

  if (FirmwareSetupSupported ()) {
    if (ConsoleConfirm (L"Press [Enter] to reboot into firmware setup now, or any other key to halt.")) {
      ConsolePrint (L"Rebooting into firmware setup...\n");
      RebootToFirmwareSetup ();
      // Only reached if the reset request itself failed.
      ConsolePrint (L"ERROR: could not enter firmware setup automatically.\n");
    }
  } else {
    ConsolePrint (L"This firmware cannot switch to setup automatically.\n");
  }

  ConsolePrint (L"\nPlease reboot manually and enable the Network Stack. Halting.\n");
  FirmwareHalt ();
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS       Status;
  NET_IPV4_CONFIG  Ip;
  FAULT_INFO       Fault;
  UINTN            Steps;
  BOOLEAN          Completed;

  ConsoleInit ();

  ConsolePrint (L"Disabling firmware watchdog... ");
  FirmwareDisableWatchdog ();
  ConsolePrint (L"OK\n");

  ConsolePrint (L"Initializing fault handler... ");
  Status = FaultInit ();
  if (!EFI_ERROR (Status)) {
    ConsolePrint (L"OK\n");
  } else {
    ConsolePrint (L"FAIL (Error %r)\n", Status);
    ConsolePrint (L"Running without fault sandbox! This may crash!\n");
  }

  if (!EFI_ERROR (Status)) {
    ConsolePrint (L"Fault handler self-test... ");
    if (FaultSelfTest (&Fault) == EFI_DEVICE_ERROR) {
      ConsolePrint (L"OK (Caught %a at RIP 0x%lx)\n", FaultName (Fault.Vector), Fault.Rip);
    } else {
      ConsolePrint (L"FAIL\n");
      ConsolePrint (L"Running without fault sandbox! This may crash!\n");
    }

    ConsolePrint (L"Single-step self-test... ");
    if ((FaultStepSelfTest (&Steps, &Completed) == EFI_SUCCESS) && Completed) {
      ConsolePrint (L"OK (%u #DB traps, resumed)\n", (UINT32)Steps);
    } else {
      ConsolePrint (L"FAIL (no single-step resume; stepping/breakpoints unavailable)\n");
    }
  }

  ConsolePrint (L"Checking UEFI network availability... ");
  if (NetIsAvailable ()) {
    ConsolePrint (L"OK\n");
  } else {
    ConsolePrint (L"FAIL\n");
    HandleNetworkUnavailable ();  // Does not return
  }

  ConsolePrint (L"Requesting DHCP lease... ");
  Status = NetAcquireIpv4ViaDhcp (&Ip, 30000);
  if (EFI_ERROR (Status)) {
    ConsolePrint (L"FAIL (%r)\n", Status);
    ConsolePressAnyKey ();
    return Status;
  }

  ConsolePrint (L"OK\n");
  ConsolePrint (
    L"  IP:   %u.%u.%u.%u\n",
    Ip.Address.Addr[0],
    Ip.Address.Addr[1],
    Ip.Address.Addr[2],
    Ip.Address.Addr[3]
    );
  ConsolePrint (
    L"  Mask: %u.%u.%u.%u\n",
    Ip.SubnetMask.Addr[0],
    Ip.SubnetMask.Addr[1],
    Ip.SubnetMask.Addr[2],
    Ip.SubnetMask.Addr[3]
    );

  ConsolePrint (L"Starting ZMP server on TCP port %u...\n", ZMP_TCP_PORT);
  Status = ServerRun (ZMP_TCP_PORT);

  // ServerRun only returns on a fatal error.
  ConsolePrint (L"Server stopped: %r\n", Status);
  ConsolePressAnyKey ();

  return Status;
}
