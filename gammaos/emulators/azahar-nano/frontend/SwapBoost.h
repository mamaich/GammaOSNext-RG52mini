// More compressed swap while a 3DS game runs on a low memory console.
//
// A 3DS game with its GPU memory needs more than a 1 GB console (the RG DS Plus) has, so part of
// it lives in zram. The console's zram is sized for everything else it runs, and once its slots
// are used the rest goes to the swap partition on the SD card, where every page read back is a
// wait the game shows as a long frame (Pokemon Omega Ruby demo, battle scenes: 31.6 s of long
// frames in two minutes, 15.7 s with this).
//
// So on a console with ro.config.low_ram the emulator adds a second zram device of the size
// and compressor of the first, at the same swap priority, for as long as it runs. The system's
// own device and reclaim settings are left alone. It is taken away after the emulator has gone
// (its pages are free by then, so that takes well under a second): init runs
// `azahar-nano --swap-restore` when the service stops, however it stopped (azahar-nano.rc).
// A device left behind all the same is used again by the next game instead of a new one.
// sys.gammaos.azahar_nano.swap_boost keeps the device's number while it is there.
// persist.gammaos.azahar_nano.swap_boost=0: nothing is added.

#pragma once

namespace azahar_nano::swapboost {

// the game is about to load: the second device, when this console wants one
void add();
// the emulator has gone: the device taken away (the --swap-restore run)
void restoreAfterExit();

} // namespace azahar_nano::swapboost
