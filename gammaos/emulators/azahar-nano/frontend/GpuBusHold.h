// The Adreno driver's split GPU bus vote, off while the game runs.
//
// With kgsl's bus_split on (its default) the GPU's memory bus vote is made apart from its
// clock level, and every wake of the GPU from idle sends a new vote (interconnect requests
// answered by the RPM, several round trips) that a submission made meanwhile waits for. On
// the Retroid Pocket Duo Lite (Adreno 610) a 3DS game's submissions waited 2 to 6 ms on it a
// few times every 30 s (melonds-nano's DS games about twice a second, a vblank lost each
// time); with the split off the vote follows the GPU's level and the waits are gone, the DDR
// clock lower rather than higher (1230 against 1360 MHz on average, the DS sync test).
//
// So while the game runs the node is set to 0, and the value found goes back when it stops:
// the menu, a sleep, the end of the session and a crash (sessionDone). While it is held
// sys.gammaos.nano.kgsl_bus_split_restore keeps the value, and the home puts it back after a
// session that ended without doing so (a SIGKILL). A GPU without the node has nothing to do.
// persist.gammaos.azahar_nano.bus_split=keep: the node is left alone.

#pragma once

namespace azahar_nano {

// the game runs: the split off (once, again after a release)
void gpuBusHold();
// the game stopped: the value found put back
void gpuBusRelease();
// the same without the lock (open, write and close only, plus one property write): the crash
// handler and the session's end, when nothing holds it any more
void gpuBusReleaseNow();

} // namespace azahar_nano
