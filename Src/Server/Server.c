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
#include "Zmp/Zmp.h"

#define SERVER_POLL_INTERVAL_US  1000
//
// Must hold the largest message: an UPLOAD carrying a whole 16 KiB microcode blob
// plus its header fields, with headroom. The u16 frame length still caps a single
// frame at 65535; larger blobs would arrive chunked.
//
#define ZMP_MAX_FRAME            32768

//
// A response is sent as one write: the u16 length prefix followed by the message,
// which ZmpDispatch builds straight into mRespBuf after the prefix.
//
#define ZMP_LEN_PREFIX           2

STATIC UINT8  mFrameBuf[ZMP_MAX_FRAME];
STATIC UINT8  mRespBuf[ZMP_LEN_PREFIX + ZMP_MAX_FRAME];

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

//
// Receive exactly Count bytes into Buffer (TCP may deliver partial reads).
// Returns EFI_CONNECTION_FIN when the peer has closed.
//
STATIC
EFI_STATUS
TcpReceiveExact (
  IN  EFI_TCP4_PROTOCOL  *Tcp,
  OUT UINT8              *Buffer,
  IN  UINTN              Count
  )
{
  EFI_STATUS             Status;
  EFI_TCP4_RECEIVE_DATA  RxData;
  EFI_TCP4_IO_TOKEN      RxToken;

  while (Count > 0) {
    ZeroMem (&RxData, sizeof (RxData));
    ZeroMem (&RxToken, sizeof (RxToken));
    RxData.DataLength                      = (UINT32)Count;
    RxData.FragmentCount                   = 1;
    RxData.FragmentTable[0].FragmentLength  = (UINT32)Count;
    RxData.FragmentTable[0].FragmentBuffer  = Buffer;
    RxToken.Packet.RxData                  = &RxData;
    RxToken.CompletionToken.Status         = EFI_NOT_READY;

    Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NullNotify, NULL, &RxToken.CompletionToken.Event);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Status = Tcp->Receive (Tcp, &RxToken);
    if (!EFI_ERROR (Status)) {
      Status = WaitToken (Tcp, &RxToken.CompletionToken);
    }

    gBS->CloseEvent (RxToken.CompletionToken.Event);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (RxData.DataLength == 0) {
      return EFI_CONNECTION_FIN;
    }

    Buffer += RxData.DataLength;
    Count  -= RxData.DataLength;
  }

  return EFI_SUCCESS;
}

//
// Transmit all Count bytes from Buffer as one pushed segment stream.
//
STATIC
EFI_STATUS
TcpTransmitAll (
  IN EFI_TCP4_PROTOCOL  *Tcp,
  IN UINT8              *Buffer,
  IN UINTN              Count
  )
{
  EFI_STATUS              Status;
  EFI_TCP4_TRANSMIT_DATA  TxData;
  EFI_TCP4_IO_TOKEN       TxToken;

  ZeroMem (&TxData, sizeof (TxData));
  ZeroMem (&TxToken, sizeof (TxToken));
  TxData.Push                            = TRUE;
  TxData.DataLength                      = (UINT32)Count;
  TxData.FragmentCount                   = 1;
  TxData.FragmentTable[0].FragmentLength  = (UINT32)Count;
  TxData.FragmentTable[0].FragmentBuffer  = Buffer;
  TxToken.Packet.TxData                  = &TxData;
  TxToken.CompletionToken.Status         = EFI_NOT_READY;

  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NullNotify, NULL, &TxToken.CompletionToken.Event);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Tcp->Transmit (Tcp, &TxToken);
  if (!EFI_ERROR (Status)) {
    Status = WaitToken (Tcp, &TxToken.CompletionToken);
  }

  gBS->CloseEvent (TxToken.CompletionToken.Event);
  return Status;
}

//
// Gracefully close a connection (send FIN) so the peer sees a clean disconnect
// instead of a hang, then let the caller release the child.
//
STATIC
VOID
TcpClose (
  IN EFI_TCP4_PROTOCOL  *Conn
  )
{
  EFI_STATUS            Status;
  EFI_TCP4_CLOSE_TOKEN  CloseToken;

  ZeroMem (&CloseToken, sizeof (CloseToken));
  CloseToken.AbortOnClose           = FALSE; // graceful close (FIN), not a reset
  CloseToken.CompletionToken.Status = EFI_NOT_READY;

  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, NullNotify, NULL, &CloseToken.CompletionToken.Event);
  if (EFI_ERROR (Status)) {
    return;
  }

  if (!EFI_ERROR (Conn->Close (Conn, &CloseToken))) {
    WaitToken (Conn, &CloseToken.CompletionToken);
  }

  gBS->CloseEvent (CloseToken.CompletionToken.Event);
}

//
// Serve one connection: read u16-length-prefixed frames, dispatch each as a ZMP
// message and send the response, until the peer closes or an error occurs.
//
STATIC
VOID
ServeConnection (
  IN EFI_TCP4_PROTOCOL  *Conn
  )
{
  EFI_STATUS  Status;
  UINT8       Header[2];
  UINT16      Len;
  UINTN       RespLen;

  for ( ; ;) {
    Status = TcpReceiveExact (Conn, Header, sizeof (Header));
    if (EFI_ERROR (Status)) {
      break; // EFI_CONNECTION_FIN / reset / error
    }

    Len = (UINT16)(Header[0] | (Header[1] << 8));

    if ((UINTN)Len > sizeof (mFrameBuf)) {
      ConsolePrint (L"Frame too large (%u bytes); closing connection.\n", Len);
      break;
    }

    if (Len > 0) {
      Status = TcpReceiveExact (Conn, mFrameBuf, Len);
      if (EFI_ERROR (Status)) {
        break;
      }
    }

    Status = ZmpDispatch (
               mFrameBuf,
               Len,
               mRespBuf + ZMP_LEN_PREFIX,
               sizeof (mRespBuf) - ZMP_LEN_PREFIX,
               &RespLen
               );
    if (EFI_ERROR (Status)) {
      ConsolePrint (L"Message dispatch failed: %r; closing connection.\n", Status);
      break;
    }

    //
    // Send the response frame, u16 LE length prefix + response message, in ONE write:
    // sent as two, the TCP stack holds the message back (Nagle) until the client ACKs
    // the 2-byte prefix, which it delays, adding tens of ms to every round trip.
    //
    mRespBuf[0] = (UINT8)(RespLen & 0xFF);
    mRespBuf[1] = (UINT8)((RespLen >> 8) & 0xFF);

    Status = TcpTransmitAll (Conn, mRespBuf, ZMP_LEN_PREFIX + RespLen);

    if (EFI_ERROR (Status)) {
      break;
    }
  }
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
  EFI_TCP4_OPTION               Option;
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

  //
  // Turn Nagle off: every reply is a whole frame written at once, so there is nothing
  // to coalesce, and holding a reply's last segment for an ACK only adds latency.
  // A ControlOption replaces every option, so keep the stack's other defaults (zero
  // fields fall back to them; the two flags below would otherwise be switched off).
  // Accepted connections inherit these options from the listener.
  //
  ZeroMem (&Option, sizeof (Option));
  Option.EnableNagle         = FALSE;
  Option.EnableTimeStamp     = TRUE;
  Option.EnableWindowScaling = TRUE;
  Config.ControlOption       = &Option;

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

  if (EFI_ERROR (Status) && (Status != EFI_NO_MAPPING)) {
    //
    // A TCP stack that rejects the options still serves with its defaults.
    //
    ConsolePrint (L"TCP options rejected (%r); using the defaults.\n", Status);
    Config.ControlOption = NULL;
    Status               = Listener->Configure (Listener, &Config);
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

      ServeConnection (Conn);
      TcpClose (Conn);
      ConsolePrint (L"Client disconnected\n");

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
