/* GammaOS: the straight path of the A32 recompiler on ARM64 hosts.
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/arm64/a32_straight_decode.h"

namespace Dynarmic::Backend::Arm64::Straight {

namespace {

constexpr u32 Bits(u32 word, int high, int low) {
    return (word >> low) & ((1u << (high - low + 1)) - 1);
}
constexpr bool Bit(u32 word, int n) {
    return ((word >> n) & 1) != 0;
}
constexpr u32 RotateRight(u32 value, u32 by) {
    by &= 31;
    return by == 0 ? value : (value >> by) | (value << (32 - by));
}

enum : u8 { AND, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN };

constexpr bool IsCompare(u8 alu) {
    return alu >= TST && alu <= CMN;
}
constexpr bool IsLogical(u8 alu) {
    return alu == AND || alu == EOR || alu == TST || alu == TEQ || alu >= ORR;
}

/// The shifted register operand in bits 11..0. False for the forms left to the IR path.
bool ShiftedOperand(u32 word, Decoded& d) {
    d.rm = static_cast<u8>(Bits(word, 3, 0));
    const u32 type = Bits(word, 6, 5);
    if (Bit(word, 4)) {
        if (Bit(word, 7)) {
            return false;
        }
        d.shift_by_register = true;
        d.rs = static_cast<u8>(Bits(word, 11, 8));
        d.shift = static_cast<ShiftKind>(type);
        // r15 as an operand of a register shifted form is unpredictable
        return d.rm != 15 && d.rs != 15;
    }
    u32 amount = Bits(word, 11, 7);
    switch (type) {
    case 0:
        d.shift = ShiftKind::Left;
        break;
    case 1:
        d.shift = ShiftKind::RightLogical;
        amount = amount == 0 ? 32 : amount;
        break;
    case 2:
        d.shift = ShiftKind::RightArithmetic;
        amount = amount == 0 ? 32 : amount;
        break;
    default:
        d.shift = amount == 0 ? ShiftKind::RotateCarry : ShiftKind::Rotate;
        amount = amount == 0 ? 1 : amount;
        break;
    }
    d.shift_amount = static_cast<u8>(amount);
    return true;
}

Decoded DecodeAlu(u32 word, Decoded d) {
    d.alu = static_cast<u8>(Bits(word, 24, 21));
    d.sets_flags = Bit(word, 20);
    d.rn = static_cast<u8>(Bits(word, 19, 16));
    d.rd = static_cast<u8>(Bits(word, 15, 12));
    if (IsCompare(d.alu) && !d.sets_flags) {
        return {};
    }
    if (Bit(word, 25)) {
        const u32 rotation = Bits(word, 11, 8) * 2;
        d.immediate = true;
        d.imm = RotateRight(Bits(word, 7, 0), rotation);
        d.imm_carry = rotation == 0 ? 2 : static_cast<u8>(d.imm >> 31);
    } else if (!ShiftedOperand(word, d)) {
        return {};
    }
    // Writing r15 is a jump (and with S a return from an exception): the IR path's.
    if (!IsCompare(d.alu) && d.rd == 15) {
        return {};
    }
    d.kind = Kind::Alu;
    return d;
}

Decoded DecodeWordByte(u32 word, Decoded d) {
    const bool load = Bit(word, 20);
    d.kind = load ? Kind::Load : Kind::Store;
    d.size_log2 = Bit(word, 22) ? 0 : 2;
    d.pre_index = Bit(word, 24);
    d.up = Bit(word, 23);
    d.writeback = !d.pre_index || Bit(word, 21);
    d.rn = static_cast<u8>(Bits(word, 19, 16));
    d.rd = static_cast<u8>(Bits(word, 15, 12));
    if (!d.pre_index && Bit(word, 21)) {
        return {}; // LDRT and the like
    }
    if (!Bit(word, 25)) {
        d.immediate = true;
        d.imm = Bits(word, 11, 0);
    } else {
        if (Bit(word, 4) || !ShiftedOperand(word, d) || d.rm == 15) {
            return {};
        }
    }
    // A load into r15 is a jump; a store of r15 and r15 as a base that is written back are
    // left out as well.
    if (d.rd == 15 || (d.writeback && (d.rn == 15 || d.rn == d.rd))) {
        return {};
    }
    return d;
}

Decoded DecodeHalfSigned(u32 word, Decoded d) {
    const bool load = Bit(word, 20);
    const u32 sh = Bits(word, 6, 5);
    if (!load && sh != 1) {
        return {}; // LDRD / STRD
    }
    d.kind = load ? Kind::Load : Kind::Store;
    d.size_log2 = sh == 2 ? 0 : 1;
    d.sign_extend = load && sh >= 2;
    d.pre_index = Bit(word, 24);
    d.up = Bit(word, 23);
    d.writeback = !d.pre_index || Bit(word, 21);
    d.rn = static_cast<u8>(Bits(word, 19, 16));
    d.rd = static_cast<u8>(Bits(word, 15, 12));
    if (!d.pre_index && Bit(word, 21)) {
        return {};
    }
    if (Bit(word, 22)) {
        d.immediate = true;
        d.imm = (Bits(word, 11, 8) << 4) | Bits(word, 3, 0);
    } else {
        d.rm = static_cast<u8>(Bits(word, 3, 0));
        d.shift = ShiftKind::Left;
        d.shift_amount = 0;
        if (d.rm == 15) {
            return {};
        }
    }
    if (d.rd == 15 || (d.writeback && (d.rn == 15 || d.rn == d.rd))) {
        return {};
    }
    return d;
}

Decoded DecodeMany(u32 word, Decoded d) {
    const bool load = Bit(word, 20);
    d.kind = load ? Kind::LoadMany : Kind::StoreMany;
    d.pre_index = Bit(word, 24);
    d.up = Bit(word, 23);
    d.writeback = Bit(word, 21);
    d.rn = static_cast<u8>(Bits(word, 19, 16));
    d.list = static_cast<u16>(Bits(word, 15, 0));
    // User mode registers / exception return (S), an empty list, r15 as base, a stored r15,
    // a base that is both loaded and written back
    if (Bit(word, 22) || d.list == 0 || d.rn == 15 || (!load && (d.list & 0x8000) != 0) ||
        (d.writeback && (d.list & (1u << d.rn)) != 0)) {
        return {};
    }
    return d;
}

Decoded DecodeMultiplies(u32 word, Decoded d) {
    const u32 op = Bits(word, 23, 21);
    d.sets_flags = Bit(word, 20);
    d.rd = static_cast<u8>(Bits(word, 19, 16));
    d.rn = static_cast<u8>(Bits(word, 15, 12));
    d.rs = static_cast<u8>(Bits(word, 11, 8));
    d.rm = static_cast<u8>(Bits(word, 3, 0));
    if (d.sets_flags || d.rd == 15 || d.rs == 15 || d.rm == 15) {
        return {}; // (the flag setting forms are rare: the IR path's)
    }
    switch (op) {
    case 0:
        d.kind = Kind::Mul;
        return d;
    case 1:
        d.kind = Kind::Mul;
        d.accumulate = true;
        return d.rn == 15 ? Decoded{} : d;
    case 4:
    case 5:
    case 6:
    case 7:
        d.kind = Kind::MulLong;
        d.is_signed = (op & 2) != 0;
        d.accumulate = (op & 1) != 0;
        return d.rn == 15 || d.rn == d.rd ? Decoded{} : d;
    default:
        return {};
    }
}

} // namespace

u8 Decoded::FlagsRead() const {
    u8 read = FlagsOfCond(cond);
    if (kind == Kind::Alu) {
        if (alu == ADC || alu == SBC || alu == RSC) {
            read |= C;
        }
        if (!immediate && shift == ShiftKind::RotateCarry) {
            read |= C;
        }
        // A flag setting logical instruction hands the carry on unless its operand makes one;
        // a shift by a register may be by nothing and then hands on every flag it leaves.
        if (sets_flags && IsLogical(alu)) {
            read |= V;
            if ((immediate && imm_carry == 2) ||
                (!immediate && (shift_by_register ||
                                (shift == ShiftKind::Left && shift_amount == 0)))) {
                read |= C;
            }
        }
    }
    return read;
}

u8 Decoded::FlagsWritten() const {
    if (kind == Kind::Alu && sets_flags) {
        return NZCV;
    }
    return 0;
}

Decoded Decode(u32 pc, u32 word) {
    (void)pc;
    Decoded d;
    d.cond = static_cast<u8>(word >> 28);
    if (d.cond == 15) {
        return {};
    }
    switch (Bits(word, 27, 25)) {
    case 0:
        if ((word & 0x0FFFFFD0) == 0x012FFF10) { // BX / BLX register
            d.kind = Bit(word, 5) ? Kind::CallReg : Kind::BranchReg;
            d.rm = static_cast<u8>(Bits(word, 3, 0));
            return d.rm == 15 ? Decoded{} : d;
        }
        if ((word & 0x0FFF0FF0) == 0x016F0F10) { // CLZ
            d.kind = Kind::CountZeros;
            d.rd = static_cast<u8>(Bits(word, 15, 12));
            d.rm = static_cast<u8>(Bits(word, 3, 0));
            return d.rd == 15 || d.rm == 15 ? Decoded{} : d;
        }
        if ((word & 0x0F0000F0) == 0x00000090) { // multiplies
            return DecodeMultiplies(word, d);
        }
        if ((word & 0x0E000090) == 0x00000090) {
            if (Bits(word, 6, 5) == 0) {
                return {}; // swaps, exclusives
            }
            return DecodeHalfSigned(word, d);
        }
        if ((word & 0x0F900000) == 0x01000000) {
            return {}; // status register moves, saturating arithmetic, 16 bit multiplies
        }
        return DecodeAlu(word, d);
    case 1:
        if ((word & 0x0FB00000) == 0x03000000) { // MOVW / MOVT
            d.kind = Kind::MoveWide;
            d.alu = Bit(word, 22) ? 1 : 0;
            d.rd = static_cast<u8>(Bits(word, 15, 12));
            d.immediate = true;
            d.imm = (Bits(word, 19, 16) << 12) | Bits(word, 11, 0);
            return d.rd == 15 ? Decoded{} : d;
        }
        if ((word & 0x0F900000) == 0x03000000) {
            return {}; // MSR immediate
        }
        return DecodeAlu(word, d);
    case 2:
        return DecodeWordByte(word, d);
    case 3:
        if (Bit(word, 4)) {
            // Media: the byte and halfword extensions only
            if ((word & 0x0F8000F0) == 0x06800070 && Bits(word, 21, 20) != 1) {
                const u32 op = Bits(word, 22, 20); // 2 SXTB, 3 SXTH, 6 UXTB, 7 UXTH
                if ((op & 3) < 2) {
                    return {}; // the 16 bit pair forms
                }
                d.kind = Kind::Extend;
                d.is_signed = (op & 4) == 0;
                d.size_log2 = (op & 1) ? 1 : 0;
                d.rn = static_cast<u8>(Bits(word, 19, 16));
                d.rd = static_cast<u8>(Bits(word, 15, 12));
                d.shift_amount = static_cast<u8>(Bits(word, 11, 10) * 8);
                d.rm = static_cast<u8>(Bits(word, 3, 0));
                return d.rd == 15 || d.rm == 15 ? Decoded{} : d;
            }
            return {};
        }
        return DecodeWordByte(word, d);
    case 4:
        return DecodeMany(word, d);
    case 5:
        d.kind = Bit(word, 24) ? Kind::Call : Kind::Branch;
        d.target = pc + 8 + (static_cast<u32>(static_cast<s32>(word << 8) >> 6));
        return d;
    default:
        return {};
    }
}

} // namespace Dynarmic::Backend::Arm64::Straight
