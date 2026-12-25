# Appeal_SDL2_Network

An Appeal plugin project.

## Network API

The plugin implements the service-aware Network module API:

```text
Configure(type, host, port)
Set_HTML_Path(path)
Server()
Stop_Server()
Connect(type)
Disconnect(type)
Send(type, message)
Receive(type)
Get_IP(domain)
Run(script)
Download(remote, local)
```

`Server` opens every configured service port and accepts connections in a
background thread. Connections are assigned HTTP, Echo, Chat, or Appeal
behavior according to the port on which they arrive.

The current functional foundation provides:

- Echo responses on the Echo port.
- Chat broadcasts between clients on the Chat port.
- HTML loaded using `File_IO` from `index.html` in the `Set_HTML_Path` folder
  (default `./Resources/Network/HTML`, independent of `Set_Paths`) on
  each HTTP GET or POST request. All request URLs serve this same page;
  a missing file returns 404, and a read failure returns 500. Paths are relative
  to the host process working directory unless an absolute path is supplied.
- `Type` requests on the HTTP port that return the matching reserved port.
- Appeal `Run` and `Download` request transport.

Streaming `Net_Data_Source` execution and secondary threaded file transfers
remain future work.

## Windows build dependencies

Clone this plugin into `Plugins/Network/Appeal_SDL2_Network`.
From the plugin folder, run:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File Packaging/Windows/Install.ps1 -Build
```

The installer downloads official SDL2 2.32.8 and SDL2_net 2.2.0 MinGW packages,
verifies SHA256 checksums, and installs their x64 headers, import libraries, and
runtime DLLs locally. Downloads are cached in `.deps/downloads`. Runtime DLLs
are copied beside the plugin and the detected `Appeal.exe`; existing different
host DLLs are backed up before replacement. No system PATH changes are made.

Requires PowerShell 5.1 or later, `tar.exe`, and internet access on the first run.
`-Build` requires x64 MinGW-w64 `g++` and GNU `make` on PATH, using the same
compiler as Appeal. Omit `-Build` to install dependencies only.
Use `-AppealDirectory 'C:\path\to\Appeal'` if the host executable is elsewhere.
This selects the runtime destination; it does not move the plugin repository.

To select this plugin in Appeal's configuration, use:

```text
Add_Dynamic_Module Network Appeal_SDL2_Network
```

The Windows build expects the SDL2 and SDL2_net development packages under:

```text
.deps/windows-x64/include/SDL2
.deps/windows-x64/lib
```

Runtime DLLs alone are not sufficient to compile the plugin.

## Windows portable release

Run the release builder from PowerShell after placing the matching development
and runtime files under `.deps/windows-x64`:

```powershell
.\Packaging\Windows\Build-Release.ps1
```

The resulting ZIP can be extracted directly into the folder containing
`Appeal.exe`.

## Development status

This repository was separated from the Appeal beta development tree. Its build and installer configuration will be modernized before the first standalone release.

Generated binaries and intermediate objects are intentionally excluded from version control.

## Multiplayer Game transport
The versioned localhost/LAN Game API supports server-owned client identity, framed input/update messages, bounded queues and explicit named script publishing. See the Network Module Docs/Multiplayer.md. No remote script execution is enabled.
