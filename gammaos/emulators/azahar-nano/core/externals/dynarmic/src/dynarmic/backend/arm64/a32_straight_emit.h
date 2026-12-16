/* GammaOS: the straight path of the A32 recompiler on ARM64 hosts.
 * SPDX-License-Identifier: 0BSD
 *
 * One basic block of ARM code made into host code without the intermediate representation.
 * The block is laid out like one of the IR path's (EmittedBlockInfo), so the address space
 * links, patches and drops it the same way:
 *   - on entry the guest registers the block touches are loaded from the state into the host
 *     registers they keep for the length of the block (guest r0..r14 in host x1..x15), and
 *     the guest's NZCV into the host's flags when the block looks at or changes them;
 *   - on every way out the registers the block writes and the flags go back to the state.
 */

#pragma once

#include <functional>
#include <optional>
#include <utility>
#include <vector>

#include <mcl/stdint.hpp>
#include <oaknut/oaknut.hpp>

#include "dynarmic/backend/arm64/emit_arm64.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/interface/A32/config.h"

namespace Dynarmic::Backend::Arm64::Straight {

/// Counts for the log (kept up by the generated code only with BlockConfig::count):
/// 0 guest ticks run in straight blocks, 1 accesses finished by their cold call, 2 times the
/// state was stored on the way out of a block, 3 exits to an address in a register;
/// 4 / 5 straight blocks made and their instructions, 6 / 7 the IR path's.
extern u64 counters[8];

struct BlockConfig {
    A32::UserCallbacks* callbacks = nullptr;
    /// The host's view of the guest's address space is in Xfastmem; without it every access
    /// is a call.
    bool fastmem = false;
    bool count_cycles = true;
    bool link_blocks = true;
    size_t most_instructions = 64;
    /// Whether the access with this number (counted through the block) may go through the
    /// host's view. One that faulted there is made as a call when the block is made again.
    std::function<bool(unsigned)> may_fastmem;
    bool count = false;
    /// Size (log2) of the table of live entries the state points at; 0: there is none, and
    /// a jump to an address in a register goes through the dispatcher
    size_t live_dispatch_bits = 0;
};

struct BlockResult {
    EmittedBlockInfo info;
    /// Guest code the block was made from: [first, last] byte, the block's own first
    std::vector<std::pair<u32, u32>> source_ranges;
    size_t guest_instructions = 0;
    /// Direct successors (for translating ahead)
    std::vector<IR::LocationDescriptor> successors;
};

/// Whether a block can begin at this location at all (ARM state, little endian, no single step)
bool Startable(A32::LocationDescriptor location);

/// Emits the block at `location` at the code generator's position. Nothing is emitted and
/// nullopt returned when the first instruction there is not one of the straight path's.
std::optional<BlockResult> EmitBlock(oaknut::CodeGenerator& code, const BlockConfig& config,
                                     A32::LocationDescriptor location);

} // namespace Dynarmic::Backend::Arm64::Straight
