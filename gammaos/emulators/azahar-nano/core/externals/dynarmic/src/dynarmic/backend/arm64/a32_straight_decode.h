/* GammaOS: the straight path of the A32 recompiler on ARM64 hosts.
 * SPDX-License-Identifier: 0BSD
 *
 * ARM code is turned into host code instruction by instruction, without the intermediate
 * representation, wherever an instruction is one of the kinds below. This file names those
 * kinds and takes an instruction word apart.
 */

#pragma once

#include <mcl/stdint.hpp>

namespace Dynarmic::Backend::Arm64::Straight {

enum class Kind : u8 {
    /// Not handled here: the block ends before it and the IR path takes over.
    Other,
    /// AND EOR SUB RSB ADD ADC SBC RSC TST TEQ CMP CMN ORR MOV BIC MVN, by `alu`
    Alu,
    /// MOVW / MOVT (`alu` 0 / 1), imm = 16 bits
    MoveWide,
    Mul,        ///< rd = rm * rs (+ rn with `accumulate`)
    MulLong,    ///< rd:rn (high:low) = rm * rs, signed by `is_signed`, (+ rd:rn with `accumulate`)
    CountZeros, ///< CLZ
    Extend,     ///< SXTB UXTB SXTH UXTH (+ rn unless rn == 15), rotation in shift_amount
    Load,       ///< one byte, halfword or word
    Store,
    LoadMany,   ///< LDM, registers in `list`
    StoreMany,  ///< STM
    Branch,     ///< B
    Call,       ///< BL
    BranchReg,  ///< BX rm
    CallReg,    ///< BLX rm
};

enum class ShiftKind : u8 { Left, RightLogical, RightArithmetic, Rotate, RotateCarry };

/// Flags as bits, in the order of the host's NZCV field.
constexpr u8 N = 8, Z = 4, C = 2, V = 1, NZCV = 15;

struct Decoded {
    Kind kind = Kind::Other;
    u8 cond = 14;
    u8 alu = 0;
    bool sets_flags = false;
    u8 rd = 0, rn = 0, rm = 0, rs = 0;

    /// Second operand (Alu) or offset (Load / Store): an immediate, or rm shifted
    bool immediate = false;
    u32 imm = 0;
    /// For an immediate operand of a flag setting logical instruction: the carry out of the
    /// rotation (0 or 1), or 2 when the carry stays as it is
    u8 imm_carry = 2;
    ShiftKind shift = ShiftKind::Left;
    u8 shift_amount = 0;
    bool shift_by_register = false;

    // Load / Store
    u8 size_log2 = 2;
    bool sign_extend = false;
    bool pre_index = true;
    bool up = true;
    bool writeback = false;
    u16 list = 0;

    // Mul
    bool accumulate = false;
    bool is_signed = false;

    /// Branch / Call
    u32 target = 0;

    bool Conditional() const { return cond != 14; }
    /// Ends a block: control may go elsewhere than to the next instruction.
    bool Transfers() const {
        return kind == Kind::Branch || kind == Kind::Call || kind == Kind::BranchReg ||
               kind == Kind::CallReg || (kind == Kind::LoadMany && (list & 0x8000) != 0);
    }
    /// Flags its condition and its operation read
    u8 FlagsRead() const;
    /// Flags it writes when it runs
    u8 FlagsWritten() const;
};

/// The flags a condition code looks at
constexpr u8 FlagsOfCond(u8 cond) {
    constexpr u8 by_pair[8] = {Z, C, N, V, static_cast<u8>(C | Z), static_cast<u8>(N | V),
                               static_cast<u8>(N | Z | V), 0};
    return by_pair[(cond >> 1) & 7];
}

/// Takes the instruction at `pc` apart. Kind::Other for everything the straight path leaves to
/// the IR path (also every use of r15 that is not a plain read of the address).
Decoded Decode(u32 pc, u32 word);

} // namespace Dynarmic::Backend::Arm64::Straight
