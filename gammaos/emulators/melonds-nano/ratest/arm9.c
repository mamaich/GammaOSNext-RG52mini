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

/*
 * The GammaOS RetroAchievements test ROM, ARM9 side.
 *
 * Every frame (at the start of VBlank) it writes a 600 frame cycle into main RAM, the
 * values the fake server's synthetic set (RaTransport.cpp, kFakeSet) reads. RA flat
 * addresses (main RAM 0x02000000 = flat 0):
 *   0x200000 u32  frames since the start
 *   0x200004 u8   1 on tick 300 only (a one frame pulse)
 *   0x200008 u8   tick / 6 (0..99, a measured counter)
 *   0x20000C u8   1 on ticks 100..199 (a challenge primed), 0x20000D 1 on tick 199 (its unlock)
 *   0x20000E u8   1 on ticks 400..449 (a challenge that never unlocks), 0x20000F never 1
 *   0x200010 u8   1 on tick 200 (a leaderboard starts), 2 on tick 260 (it submits)
 *   0x200014 u32  the cycle's score, (cycle + 1) * 7
 *   0x200018 u32  the cycle
 * and in the data TCM, which it moves to 0x027C0000 (flat 0x1000000 = the TCM's first
 * byte, whatever its base): offset 0x100 holds 0x5A from tick 50 of each cycle, 0 before.
 * The top screen's backdrop changes colour with the tick, so a run is seen to be alive.
 */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;

#define REG16(a) (*(volatile u16*)(a))
#define REG32(a) (*(volatile u32*)(a))
#define VCOUNT   REG16(0x04000006)
#define DISPCNT  REG32(0x04000000)
#define POWCNT1  REG16(0x04000304)
#define BG_PAL0  REG16(0x05000000)

#define RA_BASE  0x02200000u
#define RA8(o)   (*(volatile u8*)(RA_BASE + (o)))
#define RA32(o)  (*(volatile u32*)(RA_BASE + (o)))
#define DTCM_BASE 0x027C0000u

static void move_dtcm(void)
{
    /* region 0x027C0000, 16 KB (0x200 << 5), then the TCM's enable bit in the control register */
    u32 v = DTCM_BASE | (5u << 1);
    __asm__ volatile("mcr p15, 0, %0, c9, c1, 0" : : "r"(v));
    u32 ctl;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(ctl));
    ctl |= 1u << 16;
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(ctl));
}

void main9(void)
{
    POWCNT1 = 0x8003;           /* both screens, 2D engine A, A on the top screen */
    DISPCNT = 0x00010000;       /* graphics mode, no layer: the backdrop */
    move_dtcm();
    volatile u8* dtcm = (volatile u8*)DTCM_BASE;
    dtcm[0x100] = 0;
    for (u32 frame = 1;; frame++)
    {
        while (VCOUNT >= 192) {}
        while (VCOUNT < 192) {}
        const u32 cycle = frame / 600, tick = frame % 600;
        RA32(0x00) = frame;
        RA8(0x04) = tick == 300;
        RA8(0x08) = (u8)(tick / 6);
        RA8(0x0C) = tick >= 100 && tick < 200;
        RA8(0x0D) = tick == 199;
        RA8(0x0E) = tick >= 400 && tick < 450;
        RA8(0x0F) = 0;
        RA8(0x10) = tick == 200 ? 1 : tick == 260 ? 2 : 0;
        RA32(0x14) = (cycle + 1) * 7;
        RA32(0x18) = cycle;
        dtcm[0x100] = tick >= 50 ? 0x5A : 0;
        BG_PAL0 = (u16)((tick / 20) & 0x1F) | (u16)(((cycle * 9) & 0x1F) << 10);
    }
}
