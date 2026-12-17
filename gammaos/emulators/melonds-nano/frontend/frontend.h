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

// Hooks between the frontend's main and its Platform implementation.

#ifndef MELONDS_NANO_FRONTEND_H
#define MELONDS_NANO_FRONTEND_H

#include "types.h"

namespace MelonNano
{

// called from Platform::SignalStop
void SignalStop();
// whether debug level log messages are printed
bool Verbose();
// hands a complete save to the writer thread (Platform::WriteNDSSave)
void QueueSave(const melonDS::u8* data, melonDS::u32 len);

}

#endif // MELONDS_NANO_FRONTEND_H
