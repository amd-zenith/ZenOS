/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>

#include "Console/Console.h"
#include "Firmware/Firmware.h"
#include "Net/Net.h"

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
  ConsoleInit ();

  ConsolePrint (L"Checking UEFI network availability... ");
  if (NetIsAvailable ()) {
    ConsolePrint (L"OK\n");
  } else {
    ConsolePrint (L"FAIL\n");
    HandleNetworkUnavailable ();  // Does not return
  }

  ConsolePressAnyKey ();

  return EFI_SUCCESS;
}
