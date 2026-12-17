# melonds-nano

Building it, from the source archive of a GammaOS release or from a git clone: [BUILDING.md](BUILDING.md).

melonds-nano is the Nintendo DS emulator of [GammaOS](https://github.com/TheGammaSqueeze),
built for Android handhelds with two screens, such as the Anbernic RG DS and RG DS Plus,
and for other GammaOS devices. It is melonDS with GammaOS's own frontend, renderer and
fixes on top.

The upstream melonDS source is part of this repository, and GammaOS's changes sit on top
of it, so it can follow upstream as melonDS moves on. The original melonDS readme is kept
as [README.melonDS.md](README.melonDS.md).

- Upstream: melonDS 1.1, https://github.com/melonDS-emu/melonDS (base: upstream master
  1e654443 of 14 September 2026)
- Licence: GNU GPL version 3 or later, like melonDS ([LICENSE](LICENSE))
- Privacy: [PRIVACY.md](PRIVACY.md)
- RetroAchievements: [RETROACHIEVEMENTS.md](RETROACHIEVEMENTS.md)

## What GammaOS adds

- **Frontend:** a native frontend that runs outside Android's app framework. It shows the
  two DS screens straight on the device's panels through DRM/KMS, both in step, with
  low input latency.
- **Renderer:** a Vulkan renderer with the 3D drawn at 1x up to 8x the DS resolution.
  The resolution drops for a single frame when that frame would otherwise miss 60 fps.
  Above 1x, a polygon whose edge another polygon's corner lies on is drawn out to that
  corner, so no dotted lines of background show between the tiles of a game's ground
  (the outdoor maps of Pokemon Diamond, Pearl, Platinum, HeartGold and SoulSilver):
  Display > Close Polygon Seams, on by default, per game with a per-game override
  (`persist.gammaos.melonds_nano.seam_join`; `MELONDS_VK_SEAMJOIN=0` or `1` holds it off
  or on for tests).
- **JIT:** ARM64 JIT and frame pacing work, aimed at a locked 60 fps on low-power
  handhelds.
- **Netplay:** the DS's local wireless play (multi-card play) between two consoles running
  melonds-nano, from the in-game menu's Netplay page. See Netplay below.
- **In-game menu** (Back or Guide), in the GammaOS pico style. It holds:
  - save states with slots and an automatic resume slot (a state copied from another console
    keeps this console's own wireless address when it is loaded, so the two consoles still tell
    each other apart in wireless play, as a cartridge moved between DS consoles would);
  - display, sound, controls, performance and system settings;
  - cheats;
  - per-game overrides of every setting.

  The menu, and every screen drawn with it (the DSi files and starting screens, the
  unpacking screen, the RetroAchievements cards), shows in the language the GammaOS home
  is set to (persist.sys.locale): English, Spanish, French, German, Italian, Portuguese,
  Dutch, Russian, Japanese, Korean, Simplified and Traditional Chinese, Arabic (drawn
  right to left), Turkish and Polish. The words come from common/menu/i18n,
  the home's own translations where the words are the same.
- **Accuracy** (System page, per game with a per-game override): **Accurate**, the default,
  is melonDS's own timing. **Fast** lets the ARM9 run a scanline at a time instead of 64
  cycles while the ARM7 has nothing to do, gives the divider and square root results at
  once and takes the 3D geometry engine's command time away (its commands run as they come,
  so the 3D games get the long runs too), for speed (2 to 7 % less emulation time in Pokemon
  White 2, Sonic Rush and Golden Sun); a game can then run slightly differently, as it would
  on another console (a different random seed, sound notes moved by a fraction of a
  millisecond). It changes while the game
  runs, no restart. Hardcore RetroAchievements runs Accurate. Fast keeps out what was found
  to change how games run: longer turns while both processors work (the Okamiden intro runs
  slower), batched clock ticks (Mario Kart DS music crackles, the Okamiden intro runs ahead),
  card reads in whole blocks (load timings in Diddy Kong Racing, Yoshi's Island, Zelda Phantom
  Hourglass, Sonic Rush) and DMA slices that go on with the ARM9 (a Golden Sun cutscene runs
  ahead). `persist.gammaos.melonds_nano.accuracy` (`accurate` or `fast`); `MELONDS_COARSE=0`
  or `1` forces one for tests.
- **Fast forward** with a speed setting, and the LCD screen effects GammaOS ships for
  drastic-nano (the prescale and LCD grid families).
- **Button mapping:** every DS button and every shortcut (menu, fast forward, swap
  screens, save state, load state, close lid, FPS counter level) can be bound to a button
  of the pad, or a shortcut to buttons held together, under Controls in the menu; per game
  with a per-game override. Unbound, R2 toggles the fast forward, L2 swaps the screens,
  L1 + R1 + Select saves a state and Select + Start + L1 steps the FPS counter.
- **Lid:** on a console with a lid switch, closing the lid closes the emulated DS's lid
  (the game pauses itself as on a DS); the console sleeps when the lid stays shut for
  2.5 seconds. Controls > Physical Lid Closes DS Lid turns it off.
- **Archives:** games in .nds, .zip and .7z files.
- **RetroAchievements** with softcore and hardcore modes, leaderboards, and unlocks
  earned offline that are sent later. See [RETROACHIEVEMENTS.md](RETROACHIEVEMENTS.md).

melonDS's own Qt/SDL frontend is still in the source but is not built for GammaOS.

## Netplay (local wireless play)

The in-game menu's Netplay page carries a game's local wireless play to other consoles running
melonds-nano, each console with the game:

- **Host a Session** on one console, **Join a Session** on the others: the hosting console is
  found by name on the Wi-Fi network they share. Nothing is typed.
- **Host Without a Router**: the host makes a Wi-Fi Direct group of its own on the channel of the
  router it is on (2.4 GHz with none) and the others join it as Wi-Fi Direct clients, so every
  console stays on its router. It shows under Join a Session by the console's name. A console
  whose system has no Wi-Fi Direct, or where a group cannot form, opens a Wi-Fi hotspot instead
  ("GammaOS-" and the last four characters of its serial number; the joining console leaves its
  router for the session). Everything goes back to how it was when the session ends, also after
  the emulator was killed (`melonds-nano --net-restore`, run by init).
- **From the game's own menus**, with no page opened: when a game's wireless play starts, its
  console finds the others whose games play together with it on the Wi-Fi network and links to
  them by itself, so players only use the game's create and join screens. Games play together
  when they are the same game or share a game group id, the number DS games put in their wireless
  frames (other versions of a game do: Pokemon Black 2 with White 2), as on DS consoles. A game
  that only looks for a group has the hosts' announcements passed to it directly, with no link,
  and is linked to the host it asks to join. Away from a router, a console first looks for another
  console's network and joins it; finding none, the console whose game hosts brings up its own
  (a Wi-Fi Direct group) and goes on looking while alone in it; two consoles that both brought one
  up settle on one (the lower name gives way). A console on its router does the same after a few
  seconds alone, by Wi-Fi Direct only, so it keeps its router and still meets a guest console
  that has no network; and when consoles are already linked over their router, the one whose game
  hosts brings its group up too after a few seconds, so a guest can join at any time, also in the
  middle of a lobby. Consoles on a router whose way to that host is too slow for the game (two
  access points of a mesh at home, or the router's 2.4 and 5 GHz sides: 20 to 130 ms where a frame
  allows a few) join its group for the game and go back to the router afterwards; consoles always
  link the one-hop way when they share a group. On by default; the Netplay page's
  **From the Game's Menu** row turns it off (`persist.gammaos.melonds_nano.net_auto`). Some
  consoles' Wi-Fi drops most broadcasts it receives (the Retroid Pocket Duo): consoles answer a
  console they hear by unicast, the second console dials too when the first stays silent, a
  console on another's Wi-Fi Direct group also tells the group's owner directly, and when nobody
  of the game is heard at all for a while the console looks through its network address by address,
  slowly and then more slowly still (`persist.gammaos.melonds_nano.net_sweep=0` turns that last part off).
- A session runs with the **Fast** accuracy setting (see Accuracy above), whatever the game's own
  setting, and the game's setting is back when it ends: the Netplay page's **Accuracy in a
  Session** row (Fast or Game's Setting, `persist.gammaos.melonds_nano.net_fast`) says which.
  Consoles in one session may run different settings; they still play together.
- Then the game's own wireless play is used as on DS consoles (its create and join screens). Up
  to sixteen consoles a session; a game made for fewer turns the rest away. No save state is
  loaded and fast forward stays off while a session is open. What it does on the network is in
  PRIVACY.md.

Two consoles that meet through the page play a **two-player session** instead when they can: each
console runs both players' DSes and only the buttons, touch, lid and microphone level go between them,
one frame late (DS wireless play runs inside each console, so it never waits on the Wi-Fi). The host
goes back to its game and the game starts again on both, each player with their own save and
settings; leaving the session (or the other console leaving) starts the game again alone. It needs
two consoles that can run two DSes (four cores), the same melonds-nano version and DS BIOS files, a
DS (not DSi) title, and each console with the other player's game: the same game, or the other
game of a pair (Pokemon Black 2 with White 2), found by its code and fingerprint in the console's
ROM folders, never sent. Anything else (a third console, a missing game, another version) stays
the local wireless session below, with a short note on the page. A player opening the menu stops
both consoles at a frame they agree on; a console that goes quiet shows the other player a notice,
and after 15 s a choice to wait or leave; when the two consoles go out of step (a desync, or a
frame one of them ran alone to show a notice) the host sends both DSes' state and both go on from
it. From the game's own menus the automatic local wireless stays as it is (a two-player session
has to start both DSes together, from the start of the game). `frontend/DualStart.cpp` (the start
from the page, and the game started again in the same process, nothing executed), `DualDs.cpp`, `DualNet.cpp`, `DualLink.cpp` and
`DualCapture.cpp` hold it; `persist.gammaos.melonds_nano.net_inputs=0` keeps every session local
wireless.

It is melonDS's LAN multiplayer (`src/net`, with the ENet library at `frontend/enet`), which sends
each console's wireless frames to the others and makes the host wait for the others' answers in
every frame. `frontend/Netplay.cpp` opens and follows the session, `frontend/NetLink.cpp` is the
network without a router, and `frontend/Platform.cpp` and `patches/0008-local-wireless.patch`
hold what consoles on Wi-Fi needed over a wired network: a host that goes on when a console is
silent or gone and waits again for one that fell behind, no frame dropped for having waited in a
queue, commands and ordinary frames sent reliably and in order, a radio that comes on hearing
nothing sent while it was off (games that form their group again, Sonic Rush), a join answered
within a frame, and a session announced on every network the console is on. A joined console
starts each frame as soon as its host is past the frame before, not at the time its own vblanks
would set, so it is awake when the host's command comes (two RG DS racing: a vblank missed in
0.7 to 1.2 % of frames against 3.1 to 4.1 %; `sys.gammaos.melonds_nano.mp_hoststep=0` turns it
off).

Tried between two RG DS: Diddy Kong Racing DS races at 52 to 59 frames a second (the wait for the
other console's answer costs the rest and follows the Wi-Fi of the moment), over a router and over
a Wi-Fi Direct group with both consoles still on their router; Sonic Rush's wireless battle runs.
Five consoles (two RG DS, two Retroid Pocket Duo Lites and a Retroid Pocket Duo) raced Diddy
Kong Racing from the games' menus at about 45 frames a second over a router and 46 to 51 over the
host's own Wi-Fi Direct group; the host waits for every console's answer, so each player added costs
a little. Two consoles on different access points of one home network can be 100 ms apart, which
holds a race to a crawl; the host's own network has no such hop. Eight consoles and the game's
refusal of a ninth were tried on a PC with linked emulators. Each console in a session
has a wireless address of its own, made from its serial number.

## DSi games

Every game runs on an emulated DS unless it cannot. DSi-only games, including DSiWare
downloads, run on an emulated DSi. "NDSi Enhanced" cards run in DS mode at DS speed.
The in-game menu's System > Console row (Auto / DS / DSi) changes this for one game; the
row saves it in that game's per-game override. Auto shows what it picked, for example
"Auto (DS)". DSi mode runs slower than DS mode, so use it only when a game needs it.

DSi mode needs files dumped from your own DSi. Copy them into
**Internal storage > RetroArch > system** (`/sdcard/RetroArch/system`), the folder
GammaOS uses for every system's BIOS files. melonds-nano's own `bios` folder next to its
saves works too. Any file names work, because each file is recognised by its size and
content. The usual names are:

| File | Usual names | Needed for |
| --- | --- | --- |
| DSi ARM9 BIOS (64 KB) | bios9i.bin, biosdsi9.bin, dsi_bios9.bin | every DSi game |
| DSi ARM7 BIOS (64 KB) | bios7i.bin, biosdsi7.bin, dsi_bios7.bin | every DSi game |
| DSi firmware (128 KB) | dsi_firmware.bin, dsifirmware.bin | every DSi game |
| DSi NAND (about 240 MB) | nand.bin, dsinand.bin, dsi_nand.bin | DSiWare (it holds their saves) |
| DSi SD card image | dsisd.bin, dsi_sd_card.bin | optional |

When a DSi-only game starts and a file is missing, a screen lists each file as found or
missing, and names the folder. Copy the files in, then press A (Check again) and the game
starts. B goes back to the home. A game that a DS can run falls back to DS mode, with a
notice.

DSiWare can be opened straight from the NDS ROM folder: a .nds/.dsi/.srl/.app file, or a
.zip/.7z download in Nintendo's own layout (a content file such as `00000001` next to
`tmd.1`). On the first DSi start, melonds-nano copies your NAND dump into its private data
(a progress screen shows the copy), and installs the title into that copy when the NAND
does not already have it. Your own dump is never written. The title then starts the way
a DSi starts it, through the DSi's own system menu, behind a "Starting the game" screen
(8 to 9 seconds): melonds-nano presses A for you there, so nothing is needed from you.
Started so, the title reads and writes its saves exactly as on a DSi. Saves are kept in
the copy, and a copy of each save is also written to `saves/` on exit, for backups.

The same folder may hold the DS BIOS files (bios7.bin, bios9.bin, firmware.bin). DS mode
uses them only when System > DS BIOS files is on. It is off by default, and the built-in
BIOS is used instead.

## Where things are

| Path | What it holds |
| --- | --- |
| upstream/melonDS/ | melonDS, as a git submodule, never modified in place |
| patches/ | GammaOS's changes to melonDS's own files (JIT, timing, video, audio, cartridge), applied by the build to a copy |
| core/ | the files GammaOS adds to the emulation core (the Vulkan renderer and its shaders), at the paths they take in that copy |
| frontend/ | the GammaOS frontend: display, pacing, input, audio, menu, settings, RetroAchievements |
| common/ | [nano-common](https://github.com/TheGammaSqueeze/nano-common) as a git submodule: rcheevos, the LZMA decoder, the keyboard layouts, the menu's art and its pack maker (`common/menu`), the build tools |
| build-core.sh | the build script |
| tools/source-tree.sh | puts upstream, patches/ and core/ together for the build, and turns edits back into patches |
| pgo/ | the profiles for profile guided optimisation and the layout pass |
| tools/pgo-train.sh, tools/bolt-train.sh | how those profiles are taken on a device |
| vktest/, ratest/ | the renderer comparison tool and the RetroAchievements test ROM |
| prebuilt/ | the executables build-core.sh installs, as the image ships them |
| Android.bp, melonds-nano.rc | how the GammaOS image installs and starts it |

In the GammaOS tree this repository is the git submodule `gammaos/emulators/melonds-nano`.

## Working on the emulation core

melonDS is kept exactly as upstream publishes it. `build-core.sh` copies it to the work
folder's `src/` (`out/melonds-nano/src` in a GammaOS tree, `.build/src` in a lone clone),
applies `patches/` there and adds `core/`. That copy is the tree the compiler sees.

- A file in `core/` or `frontend/` is edited where it is.
- A file melonDS has is edited in that copy. Build and test as usual, then
  run `tools/source-tree.sh update`: it rewrites `patches/` (and `core/`) from the copy.
  `patches/groups` says which patch each file's changes go to.
- `tools/source-tree.sh status` lists what was edited in the copy and is not in a patch yet.
  The build stops rather than overwrite such edits.

To move to a newer melonDS, check out the new commit in `upstream/melonDS`, run
`tools/source-tree.sh stage`, fix what no longer applies and run `update`.

## Building

```
git clone --recurse-submodules <this repository>
./build-core.sh
```

Nothing else is needed: no GammaOS tree, no Android source. `build-core.sh` finds or downloads
the Android NDK r27c, CMake and Ninja (`common/tools/toolchain.sh`; set `ANDROID_NDK` to use
an NDK r27c you already have), assembles the source tree and builds the two executables into
`prebuilt/`. A lone clone works in `.build/` here; inside a GammaOS tree the work folder is
`out/melonds-nano`, and `gammaos/build-nano-cores.sh` runs the script before the image build.
The comments at the top of the script list every option.

The result is self-contained arm64 executables that only need what every Android device has
(libc, libm, libdl, liblog, libaaudio; libvulkan is loaded at run time and DRM is driven with
plain ioctls). Beside melonDS, the build compiles from the submodule `common/` (nano-common):
- the LZMA SDK's decoder (for .7z);
- rcheevos (for RetroAchievements);
- the on-screen keyboard layouts of the GammaOS home screen.

Every push is built the same way by GitHub Actions (`.github/workflows/build.yml`); the
executables are kept as an artifact of the run, and a `v*` tag publishes them as a release.

The GammaOS image installs the executables together with the init service and the menu's
art packs (`Android.bp`).

## Third-party components in the executable

| Component | Licence | Where |
| --- | --- | --- |
| melonDS | GPL 3.0 or later | upstream/melonDS, https://github.com/melonDS-emu/melonDS |
| ENet 1.3.18 (Netplay) | MIT | frontend/enet/ (licence in LICENSE there), http://enet.bespin.org |
| Dolphin code emitter (JIT) | GPL 2.0 or later | upstream/melonDS/src/dolphin/ (licence in license_dolphin.txt there), https://github.com/dolphin-emu/dolphin |
| Teakra (DSi DSP) | MIT | upstream/melonDS/src/teakra/, https://github.com/wwylele/teakra |
| blip_buf | LGPL 2.1 or later | upstream/melonDS/src/blip-buf/ |
| FatFs | FatFs licence (BSD style) | upstream/melonDS/src/fatfs/, http://elm-chan.org/fsw/ff/ |
| xxHash | BSD 2-clause | upstream/melonDS/src/xxhash/, https://github.com/Cyan4973/xxHash |
| SHA-1 by Steve Reid | public domain | upstream/melonDS/src/sha1/ |
| tiny-AES-c | public domain (Unlicense) | upstream/melonDS/src/tiny-AES-c/, https://github.com/kokke/tiny-AES-c |
| rcheevos 12.3.0 | MIT | https://github.com/RetroAchievements/rcheevos |
| MD5 by L. Peter Deutsch (inside rcheevos) | zlib-style licence (Aladdin Enterprises) | rcheevos src/rhash/md5.c |
| LZMA SDK | public domain | https://www.7-zip.org/sdk.html |
| GammaOS on-screen keyboard layouts | Apache 2.0 | the GammaOS home screen |

Used but not part of the executable:
- **zlib:** the device's own system library, for .zip.
- **Inter typeface:** SIL Open Font License 1.1. Its glyphs are in the menu's art packs,
  and the licence ships with them as OFL.txt.
- **Noto Sans CJK, Noto Naskh Arabic UI:** SIL Open Font License 1.1,
  the copies AOSP keeps in external/noto-fonts (the same fonts the GammaOS home draws these
  scripts with). The glyphs the translations need are in the menu's language packs
  (menu/lang), and the licence ships with them as OFL-Noto.txt.
- **The Android NDK and Vulkan headers:** build time only.

## Credits

melonDS is the work of Arisotura and the melonDS contributors; see
[README.melonDS.md](README.melonDS.md). Achievements come from the RetroAchievements
community and are run with the rcheevos library. GammaOS's changes are by TheGammaSqueeze.

## Contact

Questions and bug reports go to the issue tracker of this repository.
