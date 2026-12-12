/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#ifndef ZENOS_FIRMWARE_H_
#define ZENOS_FIRMWARE_H_

#include <Uefi.h>

//
// Public facade for the Firmware group: platform/firmware control.
//

/**
  Whether the platform firmware can reboot directly into its setup (BIOS) UI.

  @retval TRUE   The firmware advertises EFI_OS_INDICATIONS_BOOT_TO_FW_UI.
  @retval FALSE  It does not, or the capability could not be queried.
**/
BOOLEAN
FirmwareSetupSupported (
  VOID
  );

/**
  Request that the next boot enters the firmware setup (BIOS) UI, then cold-reset.
  On success this function does not return (the system resets).

  @retval other  The reset request failed (e.g. the variable could not be set);
                 the system kept running.
**/
EFI_STATUS
RebootToFirmwareSetup (
  VOID
  );

/**
  Halt the system. This function never returns.
**/
VOID
FirmwareHalt (
  VOID
  );

/**
  Disable the UEFI boot-services watchdog timer. The firmware arms a ~5-minute
  watchdog before launching a boot option; a long-running application (one that
  does not return to the firmware) must disable it or it will reset the platform.
**/
VOID
FirmwareDisableWatchdog (
  VOID
  );

#endif // ZENOS_FIRMWARE_H_
