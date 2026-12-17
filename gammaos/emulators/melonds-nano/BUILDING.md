# Building melonds-nano

melonds-nano builds on a 64 bit Linux PC into `prebuilt/`. There are two ways to have the sources:
the source archive GammaOS gives with a release, and a git clone of this repository. The build
script is the same for both.

## What you need

- A 64 bit Linux PC (x86-64). The build is a cross build for arm64 Android.
- `bash`, `python3`, `rsync`, `patch`, `tar`, and `curl` or `wget`.
- The Android NDK r27c, CMake 3.25 or newer and Ninja. The build script finds them or
  downloads them into its work folder the first time (about 1.5 GB of disk for the NDK). Set
  `ANDROID_NDK` to an NDK r27c you already have to skip that download.
- About 2 GB of free disk space for the build.

## From the source archive

The archive of a GammaOS release (`GammaOS-<version>-sources-<id>.zip`) has a folder
`melonds-nano/` with everything this build reads and no git data:

- the files of this repository at the commit the release was built from;
- `upstream/melonDS/`: melonDS, every file of the commit GammaOS builds on, with
  `upstream/melonDS.pin` naming that commit. It is never edited: the build copies it,
  applies `patches/` to the copy and adds the files of `core/`.
- `common/`: the files of the shared GammaOS code this program is compiled with (the list is
  `common.files`).

Unpack it with `unzip`, which keeps the symbolic links and the file modes (a file manager's
unpacker may not), then run the build script:

    unzip GammaOS-<version>-sources-<id>.zip
    cd GammaOS-<version>-sources/melonds-nano
    ./build-core.sh

Git is not needed: the build goes through on a PC that has none. The build took about two minutes on eight cores here.

## From a git clone

    git clone --recurse-submodules <this repository>
    cd melonds-nano
    ./build-core.sh

`common/` is the submodule nano-common here, so a clone needs access to it.

## What comes out

`prebuilt/melonds-nano` (for ARMv8.2 CPUs such as the Cortex-A55) and
`prebuilt/melonds-nano-armv80` (for ARMv8.0 CPUs; the first hands over to it there).

The GammaOS image installs both in `/system/bin/`.

A console that is not registered only starts the emulators GammaOS built; a registered
console starts any build. The line "no signing key, prebuilt/module.record does not match
this build" at the end of a build says just that: your build has no GammaOS record.

## Options

The comments at the top of `build-core.sh` list every option. The ones that matter here:

- `MELONDS_NANO_JOBS=N`: parallel jobs (default: every CPU thread).
- `MELONDS_NANO_PGO=0`: build without the profile in `pgo/`. With it (the default) the
  compiler optimises the way the GammaOS build does.
- `MELONDS_NANO_BOLT=0`: skip the layout pass over the linked executable (it uses
  `pgo/melonds-nano.fdata` and the NDK's `llvm-bolt`; it is skipped by itself when the
  profile is missing). With the profile there, a pass that cannot be applied (no `llvm-bolt`,
  or the reordered code no longer fits, which happens after larger code changes) fails the
  build and leaves `prebuilt/` as it was: retrain the layout profile with
  `tools/bolt-train.sh`.
- `MELONDS_NANO_BOLT_OPTIONAL=1`: install the plain executable with a warning when the layout
  pass cannot be applied, instead of failing (it runs a few percent slower).
- `MELONDS_NANO_ARMV80=0`: build only the first executable.
- `MELONDS_NANO_WORK=<folder>`: where to build (default: `.build/` here).

To change a file melonDS has, edit it in the work folder's `src/` after a first build, build
again, and see README.md, "Working on the emulation core".
