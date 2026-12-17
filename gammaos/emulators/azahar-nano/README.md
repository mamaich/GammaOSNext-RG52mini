# azahar-nano

Building it, from the source archive of a GammaOS release or from a git clone: [BUILDING.md](BUILDING.md).

The [Azahar](https://github.com/azahar-emu/azahar) Nintendo 3DS emulator for GammaOS Nano:
a native frontend that puts both screens straight on the panels (DRM/KMS or SurfaceFlinger),
and the Azahar core built as a library the frontend loads. Both build from this repository
alone, with the Android NDK.

All of the emulation is Azahar's. This repository holds the upstream tree as a submodule, the
GammaOS changes to it as patches, the files GammaOS adds, the frontend and the build script.

In the GammaOS tree this repository is the git submodule `gammaos/emulators/azahar-nano`.

## Where things are

| Path | What it holds |
| --- | --- |
| `upstream/azahar/` | Azahar (2127.0-rc5) with its own submodules, as a git submodule, never modified in place |
| `patches/` | the GammaOS changes to Azahar's own files, applied by the build to a copy |
| `core/` | the files GammaOS adds to the core, at the paths they take in that copy |
| `frontend/` | the azahar-nano program: panels, input, the in-game menu, settings, cheats |
| `common/` | [nano-common](https://github.com/TheGammaSqueeze/nano-common) as a git submodule: the sources shared with the other nano programs, the platform headers and library stubs the frontend builds against, the build tools |
| `build.sh` | builds everything: `build-core.sh` (the core library) and `build-frontend.sh` (the program) |
| `Android.bp` | how the GammaOS image installs what `prebuilt/` holds |
| `tools/source-tree.sh` | puts upstream, `patches/` and `core/` together for the build, and turns edits back into patches |
| `pgo/` | the profile the core is optimised with |
| `prebuilt/` | the program, the core's libraries and the GPU drivers, as the image ships them |
| `tools/romscan/` | Python tools used to study a game's shaders |

`upstream/.find-ignore` keeps the Android build from picking up the `Android.bp` and
`Android.mk` files of Azahar's bundled libraries; the core is built only through CMake.

## What the patches and core/ add

- `core/src/android/app/src/main/jni/nano/`: the C interface the frontend uses
  (`frontend/AzaharNanoApi.h`), built as `libazahar-nano-core.so`.
- Renderer and core changes for GammaOS Nano: DRM-direct presentation support, deadline
  frame pacing, the GammaOS renderer tweaks (render pass and folded clears, hardware scissor,
  vertex depth, right-eye skip), per-driver pipeline caches, a persistent audio sink, save
  state fixes and the JIT warm-up cache.
- `externals/dynarmic` (patch 0002): two additions to the A32 arm64 backend used by the JIT
  warm-up (`GetCompiledBlockLocations`, `PrecompileBlocks`).
- `core/src/android/app/src/main/jni/nano/azahar_nano_content.cpp`: installing, listing and
  removing game updates and DLC (the `azn_content_*` entry points), and making a bundle ROM.

## What it runs

Every format the Azahar loader starts: `.3ds` and `.cci` (cartridge images), `.cxi` and `.app`
(a single executable), `.3dsx`, `.elf` and `.axf` (homebrew), their compressed forms `.zcci`,
`.zcxi` and `.z3dsx`, and the bundle ROMs `.bcci` and `.bcxi`: one file that carries a game
together with its update and DLC, which apply when the bundle is started, with no install.
`.cia`, `.zcia` and `.bcia` files are not games to start: they are installed (see below).

A game is told apart by its title id, not by its file: save data, save states and cheats are
named by the title id, so a game repacked as a bundle or compressed keeps them. A per-game
settings override is found by the ROM's file name (`overrides/<name>.cfg`), and when no file of
that name exists, by the title id the override file carries in its `# title` line.

## Netplay (local wireless play)

A game's local wireless play (the 3DS's own, between consoles that each run the game) is carried
to other consoles running azahar-nano:

- **From the game's own menus.** When a game starts hosting, its emulator opens a session by
  itself; when a game looks for others, its emulator finds a console playing the same game on
  the Wi-Fi network and joins it. Players only use the game's menus, at home and away from one.
  On by default; the Netplay page's **From the Game's Menu** row turns it off
  (`persist.gammaos.azahar_nano.net_auto`). Where the consoles are:
  - **No router at all:** a console whose game hosts and has nobody for 3 s brings up a network
    of its own (a Wi-Fi Direct group on channel 6, 2437 MHz, the same on every console; a hotspot
    on a system without Wi-Fi Direct). A console whose game looks for others and hears nobody
    looks for consoles' networks in a Wi-Fi scan and joins one (a door first, then the highest
    console name). A console whose game hosts always keeps its session in a network of its own:
    with two hosts in one group, the one that was a client there could hardly be reached by the
    other clients (through the group's owner, 250 to 530 ms with up to two thirds lost). A console
    that starts late joins; when the owner of the network leaves, the others find out within a
    few seconds, their games say the link was lost, and they look again.
  - **At home with a guest:** a console on its router whose game hosts also brings up a network
    beside the router, on the router's channel (its Wi-Fi Direct group, or a hotspot when the
    console keeps its router with it up), and tells it with its session. The consoles of the
    house keep playing over the router; a guest with no network of its own finds that network in
    its scan and joins it. A console on its router that hears no session of its game within 3 s
    joins a console's network it hears (a guest who hosts, or a host its router does not reach).
  - **A router that does not carry the game well:** each console that looks for a session, or is
    in one, measures the round trip to the host four times a second. A home with two access
    points (a mesh) or with consoles on the 2.4 and 5 GHz sides of one access point put 20 to 170
    ms between consoles, and such ways dropped every packet for tens of seconds in our tries. A
    console whose round trip to the host stays above 20 ms (or gets no answer) joins the host's
    network beside the router before its game joins, for the session, and has its router back
    after; meanwhile the host is kept out of its game's list. A host heard both over the router
    and in its own group is joined the one hop way.
  - A console that leaves a session (its game closed, its link lost) leaves the host game's
    network too, as on a 3DS, so the others' games are not left waiting for it; a console whose
    host is gone sees its connection lost.
- **From the Netplay page**, by hand: **Host a Session** on one console, **Join a Session** on the
  others, found by name on the Wi-Fi network they share. Nothing is typed.
- **Host Without a Router**: the host makes a Wi-Fi Direct group of its own on the channel of the
  router it is on (2.4 GHz with none) and the others join it as Wi-Fi Direct clients, so every
  console stays on its router. The group is named "DIRECT-Gm-GammaOS-" and the last four
  characters of the serial number and shows under Join a Session by the console's name. A console
  whose system has no Wi-Fi Direct, or where a group cannot form, opens a Wi-Fi hotspot instead
  (the joining console then leaves its router for the session). Everything goes back to how it
  was when the session ends, also after the emulator was killed (`azahar-nano --net-restore`,
  run by init).
- Up to eight consoles a session, as many as 3DS games take; a game made for fewer turns the rest
  away. No save state is loaded and fast forward stays off while a session is open; a console
  joining, leaving or a lost link is said on the screen.

What it does on the network: the host announces its session to the devices on the local
network (the console's session name, the game's name and title id, while its game hosts the
game's wireless beacon, and the name and frequency of the network it has up beside its router
for the session when it has one), the consoles exchange the game's wireless frames, and each sees
the others' session names and addresses. A console looking for a session or in one sends its
host a small numbered datagram four times a second, which the host answers with the same number,
the name and frequency of that network and how many consoles are in its session. A console's own
network is named "DIRECT-Gm-GammaOS-" (or "GammaOS-") and the end of its serial number, as before.
Nothing goes to the internet and no server is involved.

It builds on Azahar's own room code (`src/network`) and wireless service
(`core/hle/service/nwm`); `core/.../nano/azahar_nano_net.cpp` runs a room inside the hosting
emulator, the announcement by which it is found and the sessions opened from the game's own
menus, and `frontend/OverlayNet.cpp` and `frontend/NetLink.cpp` are the page and the network
without a router. Changes to the wireless service (patches): a console in a network keeps the
network's application data as its host's beacons carry it, a console with no friend code seed
of its own is known by its wireless address, the service tells the frontend when the game
hosts, looks for others or stops, and a Download Play host announces its title from the
running game.

Tried: Ridge Racer 3D's Versus races between two and three Retroid Pocket Duo consoles, from the
games' own menus with no step in this menu, over a router and over one console's own network;
Wi-Fi Direct groups between a Duo Lite and an RG DS (group up in about 2 s, joined in about
1.5 s, both still on their router). Mario Kart 7 does not work yet: its local play runs on
Download Play, and the copy tried has its Download Play part encrypted.

## Updates and DLC

The in-game menu's Updates and DLC page installs a game's update and DLC from decrypted `.cia`
files (also `.zcia`, and several in one `.bcia`) into the emulated SD card, lists what the
running game has, and removes it. The game is restarted to see a change. The core refuses a CIA
with encrypted content whatever keys are present: decrypt it first.

Files are offered without browsing when they sit next to the game: in the game's own folder, or
in a folder named `updates` or `dlc` inside it. Only files for the running game's title that are
not installed yet are offered; the page's file picker reaches any other file.

An install is all or nothing: the file is read whole against its own checksums before anything
is written, the title on the SD card is set aside while the new one is written, and a journal
(`sysdata/content-install.journal` in the private root) lets the next start put the old title
back when the process died on the way.

## Building

```
git clone --recurse-submodules <this repository>
./build.sh
```

Nothing else is needed: no GammaOS tree, no Android source. The scripts find or download the
Android NDK r27c, CMake and Ninja (`common/tools/toolchain.sh`; set `ANDROID_NDK` to use an
NDK r27c you already have) and work in `.build/` here. Inside a GammaOS tree they work in
`out/azahar-nano` instead, and `gammaos/build-nano-cores.sh` runs them before the image build.

- `build-core.sh` checks out `upstream/azahar` when needed, assembles the source tree
  (`src/` in the work folder), builds the core with CMake, and installs the stripped
  libraries into `prebuilt/`.
- `build-frontend.sh` builds `frontend/` with the same compiler against `common/platform`:
  the platform headers and link stubs of the Android 14 libraries the frontend uses (libgui,
  libbinder, the light HAL), which the NDK does not have.
- `AZAHAR_NANO_SKIP_BUILD=1` skips both and keeps what is committed in `prebuilt/`.
- Delete the work folder to reconfigure.

Every push is built the same way by GitHub Actions (`.github/workflows/build.yml`); the
libraries and the program are kept as an artifact of the run, and a `v*` tag publishes them
as a release.

## Working on the core

Azahar is kept exactly as upstream publishes it. The copy in the work folder's `src/`
(`out/azahar-nano/src` in a GammaOS tree, `.build/src` in a lone clone) is the tree the
compiler sees.

- A file in `core/` or `frontend/` is edited where it is.
- A file Azahar has (its submodules included) is edited in that copy. Build and
  test as usual, then run `tools/source-tree.sh update`: it rewrites `patches/` (and `core/`)
  from the copy. `patches/groups` says which patch each file's changes go to.
- `tools/source-tree.sh status` lists what was edited in the copy and is not in a patch yet.
  The build stops rather than overwrite such edits.

To move to a newer Azahar, check out the new release in `upstream/azahar`, update its
submodules, record the new pin (`git add upstream/azahar`: the tools check the pinned commit out
again while the checkout differs from it), run `tools/source-tree.sh stage`, fix what no longer
applies and run `update`. Save states made by a core built on another Azahar commit are refused
when loaded (the commit is part of every state, `build-core.sh` passes it), because their layout
differs.

## Licences

azahar-nano is under the GNU General Public License, version 3 or later (`LICENSE`, the same
text as upstream's `LICENSE.txt`): Azahar itself, `patches/` and `core/`, which change it, and
`frontend/`. Some of Azahar's bundled libraries carry licences of their own, noted in their
folders. The menu fonts in
`common/menu` are under the SIL Open Font License 1.1 (the `OFL` files there).
