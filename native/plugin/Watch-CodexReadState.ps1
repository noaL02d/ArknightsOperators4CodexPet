#Requires -Version 7.4
# Optional client for a *shared* local Codex App Server. It never starts a
# server, reads a thread transcript, changes a receipt or listens on TCP.
[CmdletBinding()]
param([string]$SocketPath)
$ErrorActionPreference = 'Stop'
if (!$SocketPath) {
  $codexHome = if ($env:CODEX_HOME) { $env:CODEX_HOME } else { Join-Path $HOME '.codex' }
  $SocketPath = Join-Path $codexHome 'app-server-control/app-server-control.sock'
}
$relay = Join-Path $PSScriptRoot 'ArknightsPetHook.exe'
if (!(Test-Path -LiteralPath $relay -PathType Leaf)) {
  throw 'Run this script from the built plugin directory beside ArknightsPetHook.exe.'
}

# The HTTP handler only connects to the specified Unix socket. Redirects and
# proxies are disabled so the WebSocket handshake cannot leave this machine.
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Net.Http;
using System.Net.Sockets;
using System.Net.WebSockets;
using System.Text;
using System.Threading;

public sealed class PetReadClient : IDisposable {
    readonly ClientWebSocket socket = new ClientWebSocket();
    readonly HttpMessageInvoker invoker;
    public PetReadClient(string path) {
        var handler = new SocketsHttpHandler {
            UseProxy = false, UseCookies = false, AllowAutoRedirect = false,
            ConnectCallback = async (_, ct) => {
                var stream = new Socket(AddressFamily.Unix, SocketType.Stream, ProtocolType.Unspecified);
                try {
                    await stream.ConnectAsync(new UnixDomainSocketEndPoint(path), ct);
                    return new NetworkStream(stream, true);
                } catch { stream.Dispose(); throw; }
            }
        };
        invoker = new HttpMessageInvoker(handler);
        using var timeout = new CancellationTokenSource(3000);
        socket.ConnectAsync(new Uri("ws://localhost/"), invoker, timeout.Token).GetAwaiter().GetResult();
    }
    public void Send(string s) {
        using var timeout = new CancellationTokenSource(3000);
        socket.SendAsync(new ArraySegment<byte>(Encoding.UTF8.GetBytes(s)), WebSocketMessageType.Text, true, timeout.Token).GetAwaiter().GetResult();
    }
    public string Read(int ms) {
        using var cts = new CancellationTokenSource(ms);
        var buffer = new byte[16384];
        using var data = new MemoryStream();
        while (true) {
            var r = socket.ReceiveAsync(new ArraySegment<byte>(buffer), cts.Token).GetAwaiter().GetResult();
            if (r.MessageType == WebSocketMessageType.Close) return null;
            if (data.Length + r.Count > 2 * 1024 * 1024) throw new InvalidDataException();
            data.Write(buffer, 0, r.Count);
            if (r.EndOfMessage) return Encoding.UTF8.GetString(data.ToArray());
        }
    }
    public void Dispose() { socket.Dispose(); invoker.Dispose(); }
}
'@

try {
  $client = [PetReadClient]::new($SocketPath)
} catch {
  throw "No shared Codex App Server at $SocketPath. The pet can still use local file notifications."
}
try {
  $client.Send('{"jsonrpc":"2.0","method":"initialize","id":1,"params":{"clientInfo":{"name":"arknights_read_state","version":"1"},"capabilities":{"experimentalApi":true}}}')
  $reply = $client.Read(5000) | ConvertFrom-Json -AsHashtable
  if ($reply.id -ne 1 -or !$reply.result) { throw 'Codex did not accept initialization.' }
  $client.Send('{"jsonrpc":"2.0","method":"initialized"}')
  Write-Host 'Listening for thread/readState/changed'
  # Resync once on connection to cover any change made while disconnected.
  & $relay --receipts-changed
  while ($null -ne ($line = $client.Read(-1))) {
    if (!$line.Contains('thread/readState/changed')) { continue }
    $eventMessage = $line | ConvertFrom-Json -AsHashtable
    if ($eventMessage.method -eq 'thread/readState/changed') {
      & $relay --receipts-changed
      Write-Verbose "Notified pet (relay exit $LASTEXITCODE)"
    }
  }
} finally {
  $client.Dispose()
}
