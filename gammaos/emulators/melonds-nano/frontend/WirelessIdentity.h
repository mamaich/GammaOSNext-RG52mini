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

// The console's own wireless address after a savestate is loaded.
//
// Each console has its own address (main.cpp makes the firmware's from the console's serial
// number), and a game takes it into its wireless chip and into its memory when it powers the
// wireless on. A state holds that memory and the chip's registers as they were on the
// console that saved it, so a state taken on another console (copied over, or from a build
// that gave every console the same address) made this console go on with the other one's
// address: two consoles then send as one, and a game drops what looks like its own frames
// (White 2 never showed the other trainer in the Union Room).
//
// After a load, KeepConsoleAddress puts this console's address back wherever the state had
// the other one in the chip (its registers and its frame memory) and in main RAM, where the game
// builds what it sends: so the game tells others it is this console, as it would after the
// cartridge moved to this DS. Left as they were: the game's copy of its own save (a save records
// the address of the console it was made on and keeps it when the cartridge moves; the
// cartridge's save memory is not touched either), and the ARM7's work RAM, where the wireless
// driver keeps its own copies (changed there, the game's wireless stopped altogether; measured on
// White 2 in the Union Room, where the chip and main RAM alone made the other trainer appear).

#ifndef MELONDS_NANO_WIRELESSIDENTITY_H
#define MELONDS_NANO_WIRELESSIDENTITY_H

namespace melonDS { class NDS; }

namespace MelonNano::WirelessIdentity
{

// After a state was loaded into nds (its own firmware already in place). Does nothing when the
// state's chip holds no address or this console's own.
void KeepConsoleAddress(melonDS::NDS& nds);

}

#endif
