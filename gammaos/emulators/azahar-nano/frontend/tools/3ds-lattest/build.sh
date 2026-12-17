#!/bin/bash
# Builds gammaos-lattest.3dsx with the devkitpro/devkitarm Docker image (libctru).
set -e
cd "$(dirname "$0")"
docker run --rm -v "$PWD":/src -w /src devkitpro/devkitarm bash -c '
  export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM
  export PATH=$DEVKITARM/bin:$DEVKITPRO/tools/bin:$PATH
  arm-none-eabi-gcc -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft -O2 -Wall \
    -D__3DS__ -I$DEVKITPRO/libctru/include -specs=3dsx.specs main.c \
    -L$DEVKITPRO/libctru/lib -lctru -o lattest.elf
  smdhtool --create "GammaOS latency test" "Input to screen latency" "GammaOS" $DEVKITPRO/libctru/default_icon.png lattest.smdh 2>/dev/null || true
  if [ -f lattest.smdh ]; then 3dsxtool lattest.elf gammaos-lattest.3dsx --smdh=lattest.smdh; else 3dsxtool lattest.elf gammaos-lattest.3dsx; fi
  chown '"$(id -u):$(id -g)"' lattest.elf gammaos-lattest.3dsx lattest.smdh 2>/dev/null || true
'
ls -l gammaos-lattest.3dsx
