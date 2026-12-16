# Building drastic-nano

drastic-nano builds on a 64 bit Linux PC into `prebuilt/`. There are two ways to have the sources:
the source archive GammaOS gives with a release, and a git clone of this repository. The build
script is the same for both.

## What you need

- A 64 bit Linux PC (x86-64). The build is a cross build for arm64 Android.
- `bash`, `python3`, `rsync`, `patch`, `tar`, and `curl` or `wget`.
- The Android NDK r27c, CMake 3.25 or newer and Ninja. The build script finds them or
  downloads them into its work folder the first time (about 1.5 GB of disk for the NDK). Set
  `ANDROID_NDK` to an NDK r27c you already have to skip that download.
- About 1 GB of free disk space for the build.

## From the source archive

The archive of a GammaOS release (`GammaOS-<version>-sources-<id>.zip`) has a folder
`drastic-nano/` with everything this build reads and no git data:

- the files of this repository at the commit the release was built from;
- `common/`: the files of the shared GammaOS code this program is compiled with (the list is
  `common.files`).

Unpack it with `unzip`, which keeps the symbolic links and the file modes (a file manager's
unpacker may not), then run the build script:

    unzip GammaOS-<version>-sources-<id>.zip
    cd GammaOS-<version>-sources/drastic-nano
    ./build.sh

Git is not needed: the build goes through on a PC that has none. The build takes well under a minute once the tools are there.

## From a git clone

    git clone --recurse-submodules <this repository>
    cd drastic-nano
    ./build.sh

`common/` is the submodule nano-common here, so a clone needs access to it.

## What comes out

`prebuilt/drastic-nano`, the frontend. The DraStic emulation core it loads
(`prebuilt/libdrastic_arm64.so`, `prebuilt/libdrastic_cpu.so`) is not built: DraStic is not open
source, and the two libraries are in this repository and in the archive as GammaOS ships them.

The GammaOS image installs it as `/system/bin/drastic-nano`, the two libraries in
`/system/lib64/`, and `data/` as `/system/etc/drastic-nano/`.

A console that is not registered only starts the emulators GammaOS built; a registered
console starts any build. The line "no signing key, prebuilt/module.record does not match
this build" at the end of a build says just that: your build has no GammaOS record.

## Options

- `DRASTIC_NANO_JOBS=N`: parallel jobs (default: every CPU thread).
- `DRASTIC_NANO_WORK=<folder>`: where to build (default: `.build/` here).
- Delete the work folder to build from nothing.

drastic-nano is a platform program: it uses Android libraries the NDK does not offer, and is
compiled against the headers and link stubs in `common/platform`.
