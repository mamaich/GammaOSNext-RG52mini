# gammaos-lattest: 3DS input-to-screen latency test

A minimal 3DS homebrew for measuring azahar-nano's latency. Every frame, right after the vblank,
it reads the buttons and the touchscreen and paints both screens solid: white while any button is
held, red while the touchscreen is touched, black otherwise. The picture goes up on the next vblank,
the shortest input-to-screen path a 3DS game can have, so anything measured beyond it is the
emulator and the display path. Start + Select quits.

## Build

    ./build.sh

needs Docker (the devkitpro/devkitarm image, with libctru) and writes `gammaos-lattest.3dsx`.

## Measure

1. Copy `gammaos-lattest.3dsx` to the device (for example `/sdcard/ROMs/n3ds/`).
2. `setprop sys.gammaos.azahar_nano.lat_probe 1` before launching azahar-nano (the probe reads
   frames on the CPU, so it turns off UBWC compression for the session).
3. Launch the homebrew, then press buttons or touch the bottom screen, about a second apart.
   Injecting with `sendevent` works too (the kernel event time is what the probe measures from).
4. Each press logs, from the kernel input event:

       latency probe: press -> read 0.1, frame ready 41.8, commit 42.0, flip done 48.9 ms

   read: azahar-nano's input thread has it; frame ready: the first frame that shows it has
   finished rendering; flip done: that frame's page flip completed. The panel scan follows.
