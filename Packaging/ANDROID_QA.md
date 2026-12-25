# Android Network build / verification record (2026-12-25)

- ABI arm64-v8a / x86_64: native compile/link PASS for module, SDL2_net, SDL2 plugin and loopback smoke executable. Android NDK r28c API26 c++_shared.
- Android branch one-line filesystem path-iterator const-reference compatibility fix. Existing path checks, protocol auth and no-overwrite behavior unchanged.
- Final ELF DT_NEEDED audit: SDL2_net, SDL2, c++_shared and Android platform libraries only. Mbed TLS 3.6.7 plus Everest/p256-m statically linked, no additional shared dependencies. Game_Host, Game_Join, Game_Send_Input, Game_Send_Update, Game_Broadcast, Game_Publish_Script, Game_Request_Script and Game_Save_Script exported.
- Supplementary Windows behavior test: existing desktop plugin unchanged. Temporary localhost game session and local generated script only; server-assigned player handshake, input, targeted update, broadcast, published script request/save and no-overwrite check PASS. No external service contacted. Host success is not Android device execution.
- Android native smoke compiled; actual Android execution/LAN test delegated to packaging owner. Build logs in Obj/Android/Network/<ABI>, host smoke log in Obj/Android/Network/Host_Behavior_QA_928f3ec6aad349769dc87dce19d7e5a8/run.log.
- No git commits/push; runtime APK manifest must include INTERNET permission for network features.
