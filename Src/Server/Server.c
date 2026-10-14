/**
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 Antonio Vázquez Blanco
 */

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/ServiceBinding.h>
#include <Protocol/Tcp4.h>

#include "Server.h"
#include "Console/Console.h"

#define SERVER_POLL_INTERVAL_US  1000

//
// Completion events are only used so the TCP driver can signal us; we poll the
// token status, so the notify does nothing.
//
STATIC
VOID
EFIAPI
NullNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  (VOID)Event;
  (VOID)Context;
}

//
// Spin, pumping the TCP state machine, until an async token completes.
//
STATIC
EFI_STATUS
WaitToken (
  IN EFI_TCP4_PROTOCOL          *Tcp,
  IN EFI_TCP4_COMPLETION_TOKEN  *Token
  )
{
  while (Token->Status == EFI_NOT_READY) {
    Tcp->Poll (Tcp);
    gBS->Stall (SERVER_POLL_INTERVAL_US);
  }

  return Token->Status;
}

EFI_STATUS
ServerRun (
  IN UINT16  Port
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  EFI_SERVICE_BINDING_PROTOCOL  *ServiceBinding;
  EFI_HANDLE                    ListenHandle;
  EFI_TCP4_PROTOCOL             *Listener;
  EFI_TCP4_CONFIG_DATA          Config;
  EFI_IP4_MODE_DATA             Ip4Mode;
  EFI_TCP4_LISTEN_TOKEN         ListenToken;
  EFI_TCP4_PROTOCOL             *Conn;
  EFI_TCP4_CONFIG_DATA          ConnConfig;
  UINT8                         *Remote;

  //
  // Locate and open the TCP4 service binding on the first network interface.
  //
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiTcp4ServiceBindingProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status) || (Count == 0)) {
    return EFI_NOT_FOUND;
  }

  Status = gBS->OpenProtocol (
                  Handles[0],
                  &gEfiTcp4ServiceBindingProtocolGuid,
                  (VOID **)&ServiceBinding,
                  gImageHandle,
                  NULL,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  FreePool (Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Create the listener child and open its TCP4 protocol.
  //
  ListenHandle = NULL;
  Status       = ServiceBinding->CreateChild (ServiceBinding, &ListenHandle);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->OpenProtocol (
                  ListenHandle,
                  &gEfiTcp4ProtocolGuid,
                  (VOID **)&Listener,
                  gImageHandle,
                  NULL,
                  EFI_OPEN_PROTOCOL_GET_PROTOCOL
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Configure as a passive listener on the default (DHCP) address.
  //
  ZeroMem (&Config, sizeof (Config));
  Config.TimeToLive                    = 64;
  Config.AccessPoint.UseDefaultAddress = TRUE;
  Config.AccessPoint.StationPort       = Port;
  Config.AccessPoint.ActiveFlag        = FALSE;

  Status = Listener->Configure (Listener, &Config);
  if (Status == EFI_NO_MAPPING) {
    // The network is not configured yet (DHCP still running). Wait for it.
    do {
      Status = Listener->GetModeData (Listener, NULL, NULL, &Ip4Mode, NULL, NULL);
      if (EFI_ERROR (Status)) {
        return Status;
      }

      gBS->Stall (SERVER_POLL_INTERVAL_US);
    } while (!Ip4Mode.IsConfigured && Ip4Mode.IsStarted);

    Status = Listener->Configure (Listener, &Config);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Accept loop: wait for a client, log it, tear the connection down, repeat.
  //
  for ( ; ;) {
    ZeroMem (&ListenToken, sizeof (ListenToken));
    ListenToken.CompletionToken.Status = EFI_NOT_READY;

    Status = gBS->CreateEvent (
                    EVT_NOTIFY_SIGNAL,
                    TPL_CALLBACK,
                    NullNotify,
                    NULL,
                    &ListenToken.CompletionToken.Event
                    );
    if (EFI_ERROR (Status)) {
      break;
    }

    Status = Listener->Accept (Listener, &ListenToken);
    if (!EFI_ERROR (Status)) {
      Status = WaitToken (Listener, &ListenToken.CompletionToken);
    }

    gBS->CloseEvent (ListenToken.CompletionToken.Event);
    if (EFI_ERROR (Status)) {
      break;
    }

    Status = gBS->OpenProtocol (
                    ListenToken.NewChildHandle,
                    &gEfiTcp4ProtocolGuid,
                    (VOID **)&Conn,
                    gImageHandle,
                    NULL,
                    EFI_OPEN_PROTOCOL_GET_PROTOCOL
                    );
    if (!EFI_ERROR (Status)) {
      ZeroMem (&ConnConfig, sizeof (ConnConfig));
      if (!EFI_ERROR (Conn->GetModeData (Conn, NULL, &ConnConfig, NULL, NULL, NULL))) {
        Remote = ConnConfig.AccessPoint.RemoteAddress.Addr;
        ConsolePrint (
          L"Client connected from %u.%u.%u.%u:%u\n",
          Remote[0],
          Remote[1],
          Remote[2],
          Remote[3],
          ConnConfig.AccessPoint.RemotePort
          );
      } else {
        ConsolePrint (L"Client connected\n");
      }

      gBS->CloseProtocol (ListenToken.NewChildHandle, &gEfiTcp4ProtocolGuid, gImageHandle, NULL);
    }

    ServiceBinding->DestroyChild (ServiceBinding, ListenToken.NewChildHandle);
  }

  //
  // Fatal error: tear the listener down before returning.
  //
  Listener->Configure (Listener, NULL);
  gBS->CloseProtocol (ListenHandle, &gEfiTcp4ProtocolGuid, gImageHandle, NULL);
  ServiceBinding->DestroyChild (ServiceBinding, ListenHandle);
  return Status;
}
