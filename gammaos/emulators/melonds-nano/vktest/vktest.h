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

// Hooks between the test tool's main and its Platform implementation.

#ifndef MELONDS_VKTEST_H
#define MELONDS_VKTEST_H

#include <string>

// called from Platform::SignalStop
void VKTest_SignalStop();
// whether debug level log messages are printed
bool VKTest_Verbose();
// where Platform::WriteNDSSave writes (empty: saves are dropped)
const std::string& VKTest_SavePath();

#endif // MELONDS_VKTEST_H
