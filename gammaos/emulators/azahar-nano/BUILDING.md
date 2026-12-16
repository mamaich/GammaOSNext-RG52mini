# Building azahar-nano

azahar-nano builds on a 64 bit Linux PC into `prebuilt/`. There are two ways to have the sources:
the source archive GammaOS gives with a release, and a git clone of this repository. The build
script is the same for both.

## What you need

- A 64 bit Linux PC (x86-64). The build is a cross build for arm64 Android.
- `bash`, `python3`, `rsync`, `patch`, `tar`, and `curl` or `wget`.
- The Android NDK r27c, CMake 3.25 or newer and Ninja. The build script finds them or
  downloads them into its work folder the first time (about 1.5 GB of disk for the NDK). Set
  `ANDROID_NDK` to an NDK r27c you already have to skip that download.
- About 6 GB of free disk space for the build.

## From the source archive

The archive of a GammaOS release (`GammaOS-<version>-sources-<id>.zip`) has a folder
`azahar-nano/` with everything this build reads and no git data:

- the files of this repository at the commit the release was built from;
- `upstream/azahar/`: Azahar with the libraries it brings, every file of the commit GammaOS builds on, with
  `upstream/azahar.pin` naming that commit. It is never edited: the build copies it,
  applies `patches/` to the copy and adds the files of `core/`.
- `common/`: the files of the shared GammaOS code this program is compiled with (the list is
  `common.files`).

Unpack it with `unzip`, which keeps the symbolic links and the file modes (a file manager's
unpacker may not), then run the build script:

    unzip GammaOS-<version>-sources-<id>.zip
    cd GammaOS-<version>-sources/azahar-nano
    ./build.sh

Git is not needed: the build goes through on a PC that has none. The core took about six minutes on eight cores here, and the work folder grows to about 4 GB; the frontend takes under a minute.

## From a git clone

    git clone --recurse-submodules <this repository>
    cd azahar-nano
    ./build.sh

`common/` is the submodule nano-common here, so a clone needs access to it.

## What comes out

`prebuilt/azahar-nano` (the frontend), `prebuilt/libazahar-nano-core.so` (the Azahar core),
`prebuilt/libc++_shared.so` from the NDK, and the four hook libraries of libadrenotools.

The GammaOS image installs the frontend as `/system/bin/azahar-nano` and the libraries in
`/system/lib64/`. The GPU driver packages GammaOS ships beside them are not built here.

A console that is not registered only starts the emulators GammaOS built; a registered
console starts any build. The line "no signing key, prebuilt/module.record does not match
this build" at the end of a build says just that: your build has no GammaOS record.

## Options

`build.sh` runs `build-core.sh` (the core, the long part) and `build-frontend.sh` (the
program); each can be run alone. The comments at their tops list every option:

- `AZAHAR_NANO_JOBS=N`: parallel jobs (default: every CPU thread). Lower it on a PC with
  little memory: the core's largest files take a lot each.
- `AZAHAR_NANO_WORK=<folder>`: where to build (default: `.build/` here).
- Delete the work folder to build from nothing.

The core is optimised with the profile in `pgo/` when it is there. The Azahar commit is
written into every save state, so a core built from this archive reads the states of the
GammaOS build of the same release.

The frontend is a platform program: it uses Android libraries the NDK does not offer, and is
compiled against the headers and link stubs in `common/platform`.
