# release-build.cmake: how the Android app players install is built, as the cache a configure starts from
# (cmake -C platform/android/release-build.cmake ...: platform/android/build-runner.sh runs it). A release's APK and
# the test flavour of the same commit (build-apk.sh RELEASE=1, TEST=1) are both made from one build configured so.
# Before 1.5.0 these were arguments each release's builder typed again from the one before (LTO off; the debug panel
# left on or off; Dave Mirra 2's three save folders or one).
#
# The values that shape the program are in the runner as one line, "zx-app-build config=... lto=... debug-ui=... game-modules=...
# dev-checks=... games=..." (ps2/CMakeLists.txt, collection/app.cpp: the app's log says it at start), and
# tools/checks/release_check.py --apk reads this file and refuses an APK whose runner says anything else. So a
# change of the method is a change of this file, and a build made another way is no release.
#
# One set() a line, NAME "VALUE" CACHE TYPE "why" FORCE: release_check.py reads these lines as text, and a build
# dir configured another way before takes these values again (FORCE), not its cache's.

# LTO off: every Android release so far (1.1.0 on). The games' code is no part of the runner here (the device makes
# each game's module, below), so the link-time optimizer has only the engine to work on.
set(ZX_ENABLE_LTO "OFF" CACHE BOOL "the release APK's method" FORCE)
# The debug panel on: Settings > Controls > Gamepad Test is the panel at its PAD tab (android1), the one way to see
# what a handheld's pad sends.
set(ZX_ENABLE_DEBUG_UI "ON" CACHE BOOL "the release APK's method" FORCE)
# No game code in the APK: each game's module is made on the device from the player's own disc, by the recompiler
# and the pinned LLVM the APK carries (build-runner.sh builds ps2_recomp too; README "The game code, made on the
# device").
set(ZX_GAME_MODULES "shared" CACHE STRING "the release APK's method" FORCE)
set(ZX_ANDROID_RECOMPILER "ON" CACHE BOOL "the release APK's method" FORCE)
# The app's flavour: none of the checkers' machinery, no logs of the runtime's.
set(ZX_DEV_CHECKS "OFF" CACHE BOOL "the release APK's method" FORCE)
set(ZX_BUILD_TEST "OFF" CACHE BOOL "the release APK's method" FORCE)
set(ZX_ENABLE_RUNTIME_LOGS "OFF" CACHE BOOL "the release APK's method" FORCE)
set(ZX_ENABLE_AGRESSIVE_LOGS "OFF" CACHE BOOL "the release APK's method" FORCE)
set(PS2X_ENABLE_IOP_RPC_TRACE "OFF" CACHE BOOL "the release APK's method" FORCE)
set(ZX_ENABLE_FFMPEG "ON" CACHE BOOL "the release APK's method" FORCE)
# The collection: the three games as platform/mac/make-app.sh and platform/windows/make-windows.ps1 name them (id,
# name, the disc's title, its ELF and the ELF's SHA-256, the memory card folders a PCSX2 save is imported from: Dave
# Mirra 2 has three, and 1.2.0 to 1.3.1 were built with the first alone).
set(ZX_APP_NAME "Z-Axis Collection" CACHE STRING "the release APK's method" FORCE)
set(ZX_APP_GAME_TITLE "Aggressive Inline (USA)" CACHE STRING "the release APK's method" FORCE)
set(ZX_APP_ELF "SLUS_203.27" CACHE STRING "the release APK's method" FORCE)
set(ZX_APP_ELF_SHA256 "1b5e170b7750487b29afd9ac9a5012e41a4e67db9c6c90fcba91511e4c688a1c" CACHE STRING "the release APK's method" FORCE)
set(ZX_APP_SAVE_DIR "BASLUS-20327CEAIGAME" CACHE STRING "the release APK's method" FORCE)
set(ZX_APP_GAMES "ai|Aggressive Inline|Aggressive Inline (USA)|SLUS_203.27|1b5e170b7750487b29afd9ac9a5012e41a4e67db9c6c90fcba91511e4c688a1c|BASLUS-20327CEAIGAME;dm2|Dave Mirra Freestyle BMX 2|Dave Mirra Freestyle BMX 2 (USA)|SLUS_201.59|7c89b999729aeaf36140248be80616cd5738b8eb79cf7bc7c90474c2d7bbdc92|BASLUS-20159BMX2GAME/BMX2SAVE.DAT,BASLUS-20159BMX2PARK,BASLUS-20159BMX2RPLY;bmx|BMX XXX|BMX XXX (USA)|SLUS_204.15|5f4033a8d0048f728b22197bb55291e34a042cc127dba4459f963883128d8f7f|BASLUS-20415BMXXXXGM" CACHE STRING "the release APK's method" FORCE)
# The device: arm64, Android 13 (API 33) on, the C++ library linked in.
set(ANDROID_ABI "arm64-v8a" CACHE STRING "the release APK's method" FORCE)
set(ANDROID_PLATFORM "android-33" CACHE STRING "the release APK's method" FORCE)
set(ANDROID_STL "c++_static" CACHE STRING "the release APK's method" FORCE)
set(CMAKE_BUILD_TYPE "Release" CACHE STRING "the release APK's method" FORCE)
