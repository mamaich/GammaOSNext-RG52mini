/*
    Copyright 2016-2026 melonDS team, RSDuck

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

#ifndef ARMJIT_LINKAGEOFFSETS_H
#define ARMJIT_LINKAGEOFFSETS_H

// ARM fields the block exit in ARMJIT_Linkage.S reads,
// checked against the class layout in ARMJIT.cpp
#define ARM_Num_offset 0x8
#define ARM_R0_offset 0x24
#define ARM_R15_offset 0x60
#define ARM_FastBlockLookupStart_offset 0xd8
#define ARM_FastBlockLookup_offset 0xe0
#define ARM_JitTimestamp_offset 0xe8
#define ARM_JitTarget_offset 0xf0
#define ARM_JitEntryBase_offset 0xf8
#define ARM_JitMemBase_offset 0x100
#define ARM_JitBlockCache_offset 0x108
// three of {u32 start, u32 size, u64* lookup}
#define ARM_JitAlt_offset 0x110
#define ARM_JitNoLink_offset 0x140
#define ARM_JitNoCache_offset 0x144
#define ARM_JitPrefetch_offset 0x150
#define ARM_JitSliceGo_offset 0x154
#define ARM_JitCounters_offset 0x158
#define ARM_JitSliceDone_offset 0x198
#define ARM_JitQuickSched_offset 0x1a0
#define ARM_JitQuickGX_offset 0x1a8
#define ARM_JitQuickFlush_offset 0x1b0
#define ARM_JitQuickARM7_offset 0x1b8
#define ARM_JitITCMSize_offset 0x148
#define ARMv5_ITCMSize_offset 0x1dc

// NDS fields from NDS::ARM9Timestamp on (the ARM9's JitTimestamp), checked
// in NDS::JitQuickSliceSetup
#define NDS_ARM9Target_rel 8
#define NDS_ARM7Timestamp_rel 16
#define NDS_ARM7Target_rel 24
#define NDS_ARM9ClockShift_rel 32
#define NDS_IE1_rel 48
#define NDS_IF1_rel 56
#define NDS_CPUStop_rel 164
// and from NDS::SchedListMask on (ARM::JitQuickSched)
#define NDS_SchedMinTimestamp_rel 8
#define NDS_SchedMinValid_rel 16
#define NDS_Running_rel 17
#define NDS_SysTimestamp_rel 24
#define NDS_TimerTimestamp_rel 48
#define NDS_TimerOverflowAt_rel 80
// GPU3D fields (ARM::JitQuickGX), checked in GPU3D::Reset; the ones past
// 4 KB are reached from the object + 4096
#define GPU3D_PipeLevel_offset 2112
#define GPU3D_GXStat_offset 2660
#define GPU3D_GeometryEnabled_hi 3336
#define GPU3D_Timestamp_hi 3632

// ARMJIT::BlockCache: 1 << ARM_BlockCacheBits entries of
// (entry offset << 32) | address at ((address ^ (address >> 9)) >> 1) & mask
#define ARM_BlockCacheBits 9

#endif
