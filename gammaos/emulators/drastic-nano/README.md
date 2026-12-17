# drastic-nano

Building it, from the source archive of a GammaOS release or from a git clone: [BUILDING.md](BUILDING.md).

The GammaOS Nano frontend for the DraStic Nintendo DS emulator: display on both panels,
input, the in-game menu, screen layouts and effects, cheats and RetroAchievements, around
the DraStic emulation core that is loaded as a library.

In the GammaOS tree this repository is the git submodule `gammaos/emulators/drastic-nano`.
It builds from a lone clone, with the Android NDK:

```
git clone --recurse-submodules <this repository>
./build.sh
```

Nothing else is needed: no GammaOS tree, no Android source. `build.sh` finds or downloads the
NDK r27c, CMake and Ninja, and builds `prebuilt/drastic-nano`. drastic-nano is a platform
program (it uses libgui, libbinder, the audio client and HALs the NDK does not offer), so it
is compiled against `common/platform`: the platform headers and link stubs of the Android 14
libraries it uses. Every push is built the same way by GitHub Actions
(`.github/workflows/build.yml`), and a `v*` tag publishes the program as a release.

## Where things are

| Path | What it holds |
| --- | --- |
| `*.cpp`, `*.h`, `CMakeLists.txt` | the frontend and how it is built |
| `common/` | [nano-common](https://github.com/TheGammaSqueeze/nano-common) as a git submodule: the sources shared with the home (the DRM presenter, the DraStic runner), rcheevos, the platform headers and library stubs, the build tools |
| `build.sh` | builds the program |
| `Android.bp`, `drastic-nano.rc` | how the GammaOS image installs and starts it |
| `data/` | what the image installs into `/system/etc/drastic-nano`: the game database, the cheat database, the BIOS and firmware files, the default touch layout and the shaders |
| `prebuilt/` | the program as `build.sh` installs it, and the DraStic emulation core as the image ships it (`libdrastic_arm64.so`, `libdrastic_cpu.so`) |
| `tests/` | DS test programs (microphone, screen sync, system) |
| `images/` | the pictures of `RETROACHIEVEMENTS.md` |

The product makefiles of the GammaOS tree (`device/phh/treble`) copy `data/` and `prebuilt/`
into the image.

## Licences

The frontend is under the Apache License 2.0 (`LICENSE`, `NOTICE`). rcheevos is under the
MIT License (`LICENSE.rcheevos`). DraStic itself is not open source; its libraries in
`prebuilt/` and the files in `data/` are shipped as they are.
