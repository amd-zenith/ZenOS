/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Guid/GlobalVariable.h>

#include "Firmware.h"

BOOLEAN
FirmwareSetupSupported (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT64      Supported;
  UINTN       Size;

  Supported = 0;
  Size      = sizeof (Supported);
  Status    = gRT->GetVariable (
                     L"OsIndicationsSupported",
                     &gEfiGlobalVariableGuid,
                     NULL,
                     &Size,
                     &Supported
                     );
  if (EFI_ERROR (Status)) {
    return FALSE;
  }

  return (BOOLEAN)((Supported & EFI_OS_INDICATIONS_BOOT_TO_FW_UI) != 0);
}

EFI_STATUS
RebootToFirmwareSetup (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT64      OsIndications;
  UINTN       Size;

  //
  // Preserve any bits already set; the variable may not exist yet (start at 0).
  //
  OsIndications = 0;
  Size          = sizeof (OsIndications);
  gRT->GetVariable (
         EFI_OS_INDICATIONS_VARIABLE_NAME,
         &gEfiGlobalVariableGuid,
         NULL,
         &Size,
         &OsIndications
         );

  OsIndications |= EFI_OS_INDICATIONS_BOOT_TO_FW_UI;

  Status = gRT->SetVariable (
                  EFI_OS_INDICATIONS_VARIABLE_NAME,
                  &gEfiGlobalVariableGuid,
                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  sizeof (OsIndications),
                  &OsIndications
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);

  // Only reached if the reset itself failed.
  return EFI_DEVICE_ERROR;
}

VOID
FirmwareHalt (
  VOID
  )
{
  CpuDeadLoop ();
}

VOID
FirmwareDisableWatchdog (
  VOID
  )
{
  // A timeout of 0 disables the watchdog (UEFI spec, SetWatchdogTimer).
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
}
