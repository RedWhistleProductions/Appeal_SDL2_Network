# Android Network component integration (Android branch)
Requires NDK r28c, API 26+, C++17/c++_shared, official SDL2 2.32.8 shared target. Uses SDL2_net 2.2.0 native and Mbed TLS 3.6.7 static libraries. Existing Network API/protocol unchanged, no desktop DLLs.

SDL2_net official release:
https://github.com/libsdl-org/SDL_net/releases/download/release-2.2.0/SDL2_net-2.2.0.tar.gz
SHA-256: 4e4a891988316271974ff4e9585ed1ef729a123d22c08bd473129179dc857feb
Mbed TLS verified existing source: Plugins/Network/Appeal_SDL2_Network/.deps/mbedtls/source, pinned release/source hash in its SOURCE.json. Disable only programs/tests/packaging, not TLS/security features.

After SDL2::SDL2:
```cmake
include("${ROOT}/Plugins/Network/Appeal_SDL2_Network/Packaging/Android.cmake")
appeal_add_android_network("${ROOT}" "${SDL_SOURCE}" "${SDL_NET_SOURCE}" "${MBEDTLS_SOURCE}")
```
Package libAppeal_Module_Network.so, libAppeal_SDL2_Network.so and libSDL2_net.so plus existing libSDL2.so/libc++_shared.so. Mbed TLS linked statically; AndroidManifest requires INTERNET permission to actually communicate over LAN or Internet. No additional network access or firewall changes required by the build.

Standalone AndroidSmoke CMake with ROOT, SDL_SOURCE, SDL_NET_SOURCE, SDL_ANDROID_LIBRARY and MBEDTLS_SOURCE, NDK toolchain, Android 26 and ABI. Native test takes plugin absolute path and unique writable directory. Tests only temporary loopback host/client handshake, server IDs, input/private/broadcast updates, explicitly requested generated script transfer and no-overwrite save. No remote execution, no outside host. Runtime acceptance by packaging lead.
