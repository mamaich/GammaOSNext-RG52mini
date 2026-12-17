/*
    Copyright 2016-2026 melonDS team, GammaOS

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

// The Adreno driver's split GPU bus vote, off while the game's frames run.
//
// With kgsl's bus_split on (its default), the GPU's memory bus vote is made apart from its
// clock level: every time the GPU wakes from idle the driver sends a new vote (an
// interconnect request answered by the RPM, several round trips) and a submission made
// meanwhile waits for it. On the Retroid Pocket Duo Lite (Adreno 610) that was a 2 to 6 ms
// wait about twice a second in the render worker, and with the frame near its budget each
// one cost a vblank: Sonic Rush lost 22 to 33 vblanks a minute with the split on, 9.5 to
// 9.9 with it off, the sync test ROM 9 against 6 to 7 (ABBA runs, 3 minutes each). With the
// split off the bus vote follows the GPU's level; the DDR clock measured lower, not higher
// (1230 against 1360 MHz on average).
//
// So while frames run the node is set to 0 and the value found is put back when they stop:
// the menu (a game standing under it), a sleep, the end of the session, a terminating
// signal (the frame loop ends) and a crash (the fatal signal handler writes it back before
// the crash goes on). sys.gammaos.nano.kgsl_bus_split_restore holds the value to put back
// while the node is held, so the home restores it after a session that ended without it
// (a SIGKILL). A device without the node (a Mali GPU: the RG DS, the RG DS Plus) has
// nothing to do. MELONDS_NANO_BUS_SPLIT=keep: the node is left alone.

#ifndef MELONDS_NANO_GPU_BUS_HOLD_H
#define MELONDS_NANO_GPU_BUS_HOLD_H

namespace MelonNano
{
namespace GpuBusHold
{

// the frames run: the split off (once; again after a Release())
void Acquire();
// the frames stopped: the value found put back
void Release();
// the fatal signals (SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE) put the value back first,
// then go on to the handlers that were there (the crash report)
void InstallCrashRestore();

}
}

#endif // MELONDS_NANO_GPU_BUS_HOLD_H
