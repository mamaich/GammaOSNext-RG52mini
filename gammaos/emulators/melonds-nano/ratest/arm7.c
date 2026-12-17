/*
    Copyright 2026 TheGammaSqueeze

    This file is part of melonds-nano.

    melonds-nano is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonds-nano is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonds-nano. If not, see http://www.gnu.org/licenses/.
*/

/* The GammaOS RetroAchievements test ROM, ARM7 side: nothing to do but wait. */

#define VCOUNT (*(volatile unsigned short*)0x04000006)

void main7(void)
{
    for (;;)
    {
        while (VCOUNT >= 192) {}
        while (VCOUNT < 192) {}
    }
}
