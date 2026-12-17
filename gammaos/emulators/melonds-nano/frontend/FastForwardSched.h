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

// Fast forward and the real time levels.
//
// The emulation thread, the render worker, the 3D scene and clock threads
// and the JIT's code generator run at SCHED_FIFO 80 (main.cpp, kPrioEmu), and
// GammaOS turns the kernel's real time throttle off (sched_rt_runtime_us -1),
// so nothing below them runs on a core while they want it. At full speed they
// block every frame. In a fast forward they never do, and the cores they hold
// are theirs for as long as it runs. The keys come from threads below them:
// the kernel polls the joypad from a work item on a per CPU kworker (normal
// priority) that is armed again on the CPU it ran on, and a Bluetooth pad's
// keys come from the Bluetooth stack. Once the poll lands on a core the
// emulation fills, no press reaches the input thread (which itself sits above
// the emulation, at 81), so R2 cannot end the fast forward and the keys stay
// as they were.
//
// While a fast forward runs:
//  - the emulation thread takes a breath (Breathe(), once a frame): when it has
//    run 8 ms without blocking it sleeps 200 us, and whatever waits on its core
//    runs then (MELONDS_NANO_FF_BREATH=<every us>,<sleep us>, 0: never; the
//    joypad's poll sleeps a few times itself, 200 us holds a whole poll). It
//    costs the fast forward at most 2.5 % and only where nothing else gave the
//    core up, and only out of the time the fast forward is ahead of real time:
//    a breath waits until the frames since the last one won that time, so the
//    game never runs slower than full speed for it (hardcore: no slow motion).
//    Only when there was no such time for 32 ms does it breathe anyway, so the
//    keys still come in (at most 0.6 %, in a scene at or below full speed);
//  - the threads at the emulator's level step down two levels, to 78: below the
//    sound feed (79, which now feeds the fast forward's sound, Audio.h), still
//    above the driver's submission thread and the GPU job workers, as at full
//    speed, and below the input thread (81) as always. That is drastic-nano's
//    step (its emulator goes a level down) on melonds-nano's levels.
//    MELONDS_NANO_FF_SCHED=off leaves them at 80. (Taking them out of real
//    time altogether, SCHED_OTHER at nice -20, was measured too: no press was
//    late, but the driver's submission thread and the GPU job workers then
//    come before the emulation and the GS title ran at 118 % instead of 153 %);
//  - the real time share is clamped: sched_rt_runtime_us to 95 % of the period
//    (MELONDS_NANO_FF_RT_SHARE=<percent>, 0 leaves it), so a real time thread
//    that still fills a core for a whole period leaves the rest of it to the
//    normal threads (the kernel accounts at the tick, so this only bounds a
//    wait to about a second: the breath is what keeps it short). The value it
//    had is kept in the property sys.gammaos.melonds_nano.rt_runtime_saved
//    until it is back.
// Exit() (the fast forward ends, and the object's end with the game) puts each
// thread and the share back exactly as they were; with no fast forward
// nothing here touches a thread or the kernel. A crash during a fast forward
// puts the share back from the fatal signal handler (installed by StartOfRun()
// before the JIT's, which hands it every fault that is not its own) and then
// goes on to the handler that was there before (the debugger's); a run that
// was killed is undone by the next start (StartOfRun()).

#ifndef MELONDS_NANO_FASTFORWARDSCHED_H
#define MELONDS_NANO_FASTFORWARDSCHED_H

#include <stdint.h>
#include <sys/types.h>


namespace MelonNano
{

class FastForwardSched
{
public:
    // emuPrio: the level of the threads that move (0: real time is off, nothing moves)
    explicit FastForwardSched(int emuPrio);
    ~FastForwardSched() { Exit(); }

    // a fast forward starts / ends (the emulation thread; cheap to call again);
    // periodUs: the display period (a frame's real time at full speed)
    void Enter(double periodUs);
    void Exit();
    // the emulation thread, once per fast forward frame (see the top)
    void Breathe();
    uint64_t Breaths = 0;           // the sleeps Breathe() took

    // once at the start of a run, before the emulator exists: the share a killed
    // run left clamped is put back, and the crash path is set up
    static void StartOfRun();

private:
    int EmuPrio = 0;
    bool Step = true;
    int SharePct = 95;
    int BreathEveryUs = 8000, BreathUs = 200;
    bool On = false;
    long LastSwitches = -1;         // the emulation thread's voluntary switches when last looked at
    int64_t LastBlockUs = 0;        // ... and when they last moved
    double PeriodUs = 16716.0;
    int64_t LastCallUs = 0;         // the previous Breathe(): a frame back
    double Ahead = 0.0;             // real time the frames since the last breath won (us)
};

}

#endif // MELONDS_NANO_FASTFORWARDSCHED_H
