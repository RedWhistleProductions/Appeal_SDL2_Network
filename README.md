# Appeal_SDL2_Network

An Appeal plugin project.

## Network API

The plugin implements the service-aware Network module API:

```text
Configure(type, host, port)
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
- A basic HTML response on the HTTP port.
- `Type` requests on the HTTP port that return the matching reserved port.
- Appeal `Run` and `Download` request transport.

Streaming `Net_Data_Source` execution and secondary threaded file transfers
remain future work.

## Windows build dependencies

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
