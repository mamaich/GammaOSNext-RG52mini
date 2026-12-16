/* GammaOS: the straight path of the A32 recompiler on ARM64 hosts.
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/arm64/a32_straight_emit.h"

#include <bit>
#include <cstddef>
#include <functional>
#include <memory>

#include <mcl/bit_cast.hpp>

#include "dynarmic/backend/arm64/a32_jitstate.h"
#include "dynarmic/backend/arm64/a32_straight_decode.h"
#include "dynarmic/backend/arm64/abi.h"

namespace Dynarmic::Backend::Arm64::Straight {

u64 counters[8] = {};

namespace {

using namespace oaknut::util;

enum : u8 { AND, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN };

// Host registers of the block's own: none of them holds anything between two instructions.
// (x16 and x17 carry the address and the value into the memory call trampolines.)
constexpr int TA = 16, TB = 17, TC = 0, TD = 19, TE = 20, TF = 21;

constexpr size_t REGS = offsetof(A32JitState, regs);
constexpr size_t NZCV_AT = offsetof(A32JitState, cpsr_nzcv);

oaknut::WReg W(int index) {
    return oaknut::WReg{index};
}
oaknut::XReg X(int index) {
    return oaknut::XReg{index};
}
/// The host register a guest register lives in for the length of a block
constexpr int Host(u8 guest) {
    return guest + 1;
}
constexpr bool IsCompare(u8 alu) {
    return alu >= TST && alu <= CMN;
}
constexpr bool IsLogical(u8 alu) {
    return alu == AND || alu == EOR || alu == TST || alu == TEQ || alu >= ORR;
}

/// A flag setting logical instruction leaves V as it is and C as well unless its operand
/// makes a carry: which of the two it hands on.
u8 HandedOn(const Decoded& d) {
    if (d.kind != Kind::Alu || !d.sets_flags || !IsLogical(d.alu)) {
        return 0;
    }
    const bool carry_stays = d.immediate ? d.imm_carry == 2
                                         : (d.shift_by_register ||
                                            (d.shift == ShiftKind::Left && d.shift_amount == 0));
    return static_cast<u8>(V | (carry_stays ? C : 0));
}

/// The flags an instruction needs to be right before it, given those needed after it
u8 FlagsBefore(const Decoded& d, u8 live_after) {
    u8 read = FlagsOfCond(d.cond);
    if (d.kind == Kind::Alu) {
        if (d.alu == ADC || d.alu == SBC || d.alu == RSC) {
            read |= C;
        }
        if (!d.immediate && !d.shift_by_register && d.shift == ShiftKind::RotateCarry) {
            read |= C;
        }
        read |= HandedOn(d) & live_after;
    }
    const bool writes = d.kind == Kind::Alu && d.sets_flags;
    if (writes && !d.Conditional()) {
        return read;
    }
    return static_cast<u8>(read | live_after);
}

/// What the straight path makes of an instruction the decoder knows: a few forms are left to
/// the IR path all the same.
bool Emittable(const Decoded& d) {
    if (d.kind == Kind::Other) {
        return false;
    }
    if (d.kind == Kind::Alu && d.shift_by_register && !d.immediate) {
        // The carry out of a shift by a register (it depends on the amount at run time)
        if (d.sets_flags && IsLogical(d.alu)) {
            return false;
        }
    }
    return true;
}

class BlockEmitter {
public:
    BlockEmitter(oaknut::CodeGenerator& code_, const BlockConfig& config_, A32::LocationDescriptor location_)
            : code(code_), config(config_), location(location_) {}

    std::optional<BlockResult> Run();

private:
    oaknut::CodeGenerator& code;
    const BlockConfig& config;
    const A32::LocationDescriptor location;
    BlockResult result;

    std::vector<Decoded> insts;
    std::vector<u32> pcs;
    std::vector<u8> live_after;
    u64 ticks = 0;
    unsigned accesses = 0;
    std::vector<std::function<void()>> cold;

    std::ptrdiff_t Here() const { return code.xptr<CodePtr>() - result.info.entry_point; }
    void Relocate(LinkTarget target) {
        result.info.relocations.emplace_back(Relocation{Here(), target});
        code.NOP();
    }

    /// Adds to one of the counters; uses the two host registers given, leaves the flags.
    void EmitCount(int which, u64 by, int a, int b) {
        if (!config.count) {
            return;
        }
        code.MOV(X(a), mcl::bit_cast<u64>(&counters[which]));
        code.LDR(X(b), X(a));
        if (oaknut::AddSubImm::is_valid(by)) {
            code.ADD(X(b), X(b), by);
        }
        code.STR(X(b), X(a));
    }

    u8 PeekFlagsNeeded(u32 pc);
    void EmitConstant(int host, u32 value) { code.MOV(W(host), value); }
    /// The host register a guest register is read from; r15 reads as the address two
    /// instructions on, put into `temp`.
    int Source(u8 guest, u32 pc, int temp) {
        if (guest != 15) {
            return Host(guest);
        }
        EmitConstant(temp, pc + 8);
        return temp;
    }
    void EmitAddConstant(int rd, int rn, s64 delta);
    int EmitShiftedOperand(const Decoded& d, u32 pc);
    void EmitAlu(const Decoded& d, u32 pc, u8 live);
    void EmitMultiply(const Decoded& d);
    void EmitAccess(bool load, u8 size_log2, bool sign_extend, int value, int address);
    void EmitSingle(const Decoded& d, u32 pc);
    void EmitMany(const Decoded& d, u32 pc, bool& loads_pc);
    void EmitInstruction(const Decoded& d, u32 pc, u8 live);
    void EmitStoreState();
    void EmitExitDirect(u32 pc);
    void EmitExitIndirect(int target);
    void EmitTerminal(const Decoded* last, u32 last_pc, u32 next_pc);
};

u8 BlockEmitter::PeekFlagsNeeded(u32 pc) {
    // What the code from `pc` on reads of the flags before it sets them: a few instructions
    // are looked at, and whatever is not settled by then counts as needed.
    u8 needed = 0, settled = 0;
    const u32 first = pc;
    for (int i = 0; i < 6 && settled != NZCV; i++, pc += 4) {
        const auto word = config.callbacks->MemoryReadCode(pc);
        if (!word) {
            break;
        }
        const Decoded d = Decode(pc, *word);
        if (d.kind == Kind::Other) {
            pc += 4;
            result.source_ranges.emplace_back(first, pc - 1);
            return static_cast<u8>(needed | (NZCV & ~settled));
        }
        needed |= d.FlagsRead() & ~settled;
        if (d.Transfers()) {
            pc += 4;
            result.source_ranges.emplace_back(first, pc - 1);
            return static_cast<u8>(needed | (NZCV & ~settled));
        }
        if (!d.Conditional()) {
            settled |= d.FlagsWritten();
        }
    }
    if (pc != first) {
        result.source_ranges.emplace_back(first, pc - 1);
    }
    return static_cast<u8>(needed | (NZCV & ~settled));
}

void BlockEmitter::EmitAddConstant(int rd, int rn, s64 delta) {
    if (delta == 0) {
        if (rd != rn) {
            code.MOV(W(rd), W(rn));
        }
    } else if (delta > 0 && delta < 4096) {
        code.ADD(W(rd), W(rn), static_cast<u32>(delta));
    } else if (delta < 0 && delta > -4096) {
        code.SUB(W(rd), W(rn), static_cast<u32>(-delta));
    } else {
        EmitConstant(TC, static_cast<u32>(delta));
        code.ADD(W(rd), W(rn), W(TC));
    }
}

/// The second operand (or the offset of an access) that is a register with a shift: the host
/// register it is in afterwards, TB unless it is the register itself.
int BlockEmitter::EmitShiftedOperand(const Decoded& d, u32 pc) {
    if (d.shift_by_register) {
        // The amount is the low byte of rs. The host shifts by the amount modulo 32, the guest
        // gives 0 (or the sign) from 32 on.
        const int rm = Host(d.rm);
        code.AND(W(TA), W(Host(d.rs)), 0xFF);
        switch (d.shift) {
        case ShiftKind::Left:
        case ShiftKind::RightLogical:
            if (d.shift == ShiftKind::Left) {
                code.LSLV(W(TB), W(rm), W(TA));
            } else {
                code.LSRV(W(TB), W(rm), W(TA));
            }
            code.SUB(W(TA), W(TA), 32);
            code.AND(W(TB), W(TB), W(TA), ASR, 31);
            break;
        case ShiftKind::RightArithmetic:
            // min(amount, 31) without the flags: 31 where amount - 32 is not negative
            code.SUB(W(TC), W(TA), 32);
            code.ASR(W(TC), W(TC), 31);
            code.AND(W(TA), W(TA), W(TC));
            code.MVN(W(TC), W(TC));
            code.AND(W(TC), W(TC), 31);
            code.ORR(W(TA), W(TA), W(TC));
            code.ASRV(W(TB), W(rm), W(TA));
            break;
        default:
            code.RORV(W(TB), W(rm), W(TA));
            break;
        }
        return TB;
    }
    const int rm = Source(d.rm, pc, TB);
    switch (d.shift) {
    case ShiftKind::Left:
        if (d.shift_amount == 0) {
            return rm;
        }
        code.LSL(W(TB), W(rm), d.shift_amount);
        return TB;
    case ShiftKind::RightLogical:
        if (d.shift_amount == 32) {
            code.MOV(W(TB), WZR);
        } else {
            code.LSR(W(TB), W(rm), d.shift_amount);
        }
        return TB;
    case ShiftKind::RightArithmetic:
        code.ASR(W(TB), W(rm), d.shift_amount == 32 ? 31 : d.shift_amount);
        return TB;
    case ShiftKind::Rotate:
        code.ROR(W(TB), W(rm), d.shift_amount);
        return TB;
    default: // the carry comes in at the top
        code.CSET(W(TC), CS);
        code.LSR(W(TB), W(rm), 1);
        code.ORR(W(TB), W(TB), W(TC), LSL, 31);
        return TB;
    }
}

void BlockEmitter::EmitAlu(const Decoded& d, u32 pc, u8 live) {
    const bool logical = IsLogical(d.alu);
    const bool compare = IsCompare(d.alu);
    // A flag setting logical instruction of the guest sets N and Z, takes C from its operand
    // and leaves V; the host's clears C and V. Where one of those two is needed afterwards
    // the flags are put together by hand.
    const bool by_hand = d.sets_flags && logical && (live & (C | V)) != 0;
    int carry_bit = -1; // the bit of rm that is the operand's carry
    if (by_hand && !d.immediate && !(d.shift == ShiftKind::Left && d.shift_amount == 0)) {
        switch (d.shift) {
        case ShiftKind::Left:
            carry_bit = 32 - d.shift_amount;
            break;
        case ShiftKind::RotateCarry:
            carry_bit = 0;
            break;
        default:
            carry_bit = d.shift_amount - 1;
            break;
        }
    }
    if (by_hand) {
        if (carry_bit >= 0 && (live & C) != 0) {
            code.UBFX(W(TF), W(Source(d.rm, pc, TF)), carry_bit, 1);
        }
        code.MRS(X(TD), oaknut::SystemReg::NZCV);
    }

    int op2;
    if (d.immediate) {
        EmitConstant(TB, d.imm);
        op2 = TB;
    } else {
        op2 = EmitShiftedOperand(d, pc);
    }
    const bool uses_rn = d.alu != MOV && d.alu != MVN;
    const int rn = uses_rn ? Source(d.rn, pc, TE) : 0;
    const int rd = compare ? TC : Host(d.rd);
    const bool s = d.sets_flags;

    switch (d.alu) {
    case ADD:
        s ? code.ADDS(W(rd), W(rn), W(op2)) : code.ADD(W(rd), W(rn), W(op2));
        return;
    case SUB:
        s ? code.SUBS(W(rd), W(rn), W(op2)) : code.SUB(W(rd), W(rn), W(op2));
        return;
    case RSB:
        s ? code.SUBS(W(rd), W(op2), W(rn)) : code.SUB(W(rd), W(op2), W(rn));
        return;
    case ADC:
        s ? code.ADCS(W(rd), W(rn), W(op2)) : code.ADC(W(rd), W(rn), W(op2));
        return;
    case SBC:
        s ? code.SBCS(W(rd), W(rn), W(op2)) : code.SBC(W(rd), W(rn), W(op2));
        return;
    case RSC:
        s ? code.SBCS(W(rd), W(op2), W(rn)) : code.SBC(W(rd), W(op2), W(rn));
        return;
    case CMP:
        code.CMP(W(rn), W(op2));
        return;
    case CMN:
        code.CMN(W(rn), W(op2));
        return;
    case AND:
    case TST:
        code.AND(W(rd), W(rn), W(op2));
        break;
    case EOR:
    case TEQ:
        code.EOR(W(rd), W(rn), W(op2));
        break;
    case ORR:
        code.ORR(W(rd), W(rn), W(op2));
        break;
    case BIC:
        code.BIC(W(rd), W(rn), W(op2));
        break;
    case MOV:
        if (rd != op2) {
            code.MOV(W(rd), W(op2));
        }
        break;
    default: // MVN
        code.MVN(W(rd), W(op2));
        break;
    }
    if (!s) {
        return;
    }
    code.TST(W(rd), W(rd)); // N and Z of the result, C and V cleared
    if (!by_hand) {
        return;
    }
    // TD: the flags as they were. Kept of them: V, and C unless the operand made a carry.
    const bool carry_stays = (HandedOn(d) & C) != 0;
    code.MRS(X(TC), oaknut::SystemReg::NZCV);
    code.AND(W(TD), W(TD), carry_stays ? 0x30000000 : 0x10000000);
    code.ORR(W(TC), W(TC), W(TD));
    if (!carry_stays && (live & C) != 0) {
        if (d.immediate) {
            if (d.imm_carry == 1) {
                code.ORR(W(TC), W(TC), 0x20000000);
            }
        } else {
            code.ORR(W(TC), W(TC), W(TF), LSL, 29);
        }
    }
    code.MSR(oaknut::SystemReg::NZCV, X(TC));
}

void BlockEmitter::EmitMultiply(const Decoded& d) {
    const int rm = Host(d.rm), rs = Host(d.rs);
    if (d.kind == Kind::Mul) {
        if (d.accumulate) {
            code.MADD(W(Host(d.rd)), W(rm), W(rs), W(Host(d.rn)));
        } else {
            code.MUL(W(Host(d.rd)), W(rm), W(rs));
        }
        return;
    }
    const int high = Host(d.rd), low = Host(d.rn);
    if (d.is_signed) {
        code.SMULL(X(TA), W(rm), W(rs));
    } else {
        code.UMULL(X(TA), W(rm), W(rs));
    }
    if (d.accumulate) {
        code.ORR(X(TB), X(low), X(high), LSL, 32);
        code.ADD(X(TA), X(TA), X(TB));
    }
    code.MOV(W(low), W(TA));
    code.LSR(X(TA), X(TA), 32);
    code.MOV(W(high), W(TA));
}

/// One load or store of the guest's at the address in host register `address` (a 32 bit
/// value; the trampolines take it in x16). Neither the address register nor the flags are
/// kept by it.
void BlockEmitter::EmitAccess(bool load, u8 size_log2, bool sign_extend, int value, int address) {
    const auto call = [this, load, size_log2, sign_extend, value, address] {
        static constexpr LinkTarget READS[] = {LinkTarget::WrappedReadMemory8, LinkTarget::WrappedReadMemory16,
                                               LinkTarget::WrappedReadMemory32};
        static constexpr LinkTarget WRITES[] = {LinkTarget::WrappedWriteMemory8, LinkTarget::WrappedWriteMemory16,
                                                LinkTarget::WrappedWriteMemory32};
        // The call keeps every register but x16 (and x17, which carries the value of a
        // store); the flags it does not keep.
        code.MRS(X(TD), oaknut::SystemReg::NZCV);
        if (address != TA) {
            code.MOV(W(TA), W(address));
        }
        if (!load) {
            code.MOV(W(TB), W(value));
        }
        Relocate(load ? READS[size_log2] : WRITES[size_log2]);
        code.MSR(oaknut::SystemReg::NZCV, X(TD));
        if (load) {
            if (sign_extend) {
                size_log2 == 0 ? code.SXTB(W(value), W(TA)) : code.SXTH(W(value), W(TA));
            } else {
                code.MOV(W(value), W(TA));
            }
        }
    };
    const unsigned number = accesses++;
    if (!config.fastmem || (config.may_fastmem && !config.may_fastmem(number))) {
        call();
        return;
    }
    const std::ptrdiff_t at = Here();
    const auto offset = oaknut::RReg{W(address)};
    if (load) {
        switch (size_log2) {
        case 0:
            sign_extend ? code.LDRSB(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW)
                        : code.LDRB(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW);
            break;
        case 1:
            sign_extend ? code.LDRSH(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW)
                        : code.LDRH(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW);
            break;
        default:
            code.LDR(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW);
            break;
        }
    } else {
        switch (size_log2) {
        case 0:
            code.STRB(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW);
            break;
        case 1:
            code.STRH(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW);
            break;
        default:
            code.STR(W(value), Xfastmem, offset, oaknut::IndexExt::UXTW);
            break;
        }
    }
    // Where the host's view has nothing at that address the access faults and goes on in
    // the block's cold code, which makes it as a call and comes back behind it.
    auto back = std::make_shared<oaknut::Label>();
    cold.emplace_back([this, at, call, back, number] {
        // (the address space notes the access as one that faults and drops the block; this
        // code finishes the access all the same, and the block is made again without it)
        result.info.fastmem_patch_info.emplace(
            at, FastmemPatchInfo{
                    .marker = DoNotFastmemMarker{IR::LocationDescriptor{location}, number},
                    .fc = FakeCall{.call_pc = mcl::bit_cast<u64>(code.xptr<void*>())},
                    .recompile = true,
                });
        EmitCount(1, 1, TC, TD);
        call();
        code.B(*back);
    });
    code.l(*back);
}

void BlockEmitter::EmitSingle(const Decoded& d, u32 pc) {
    const bool load = d.kind == Kind::Load;
    // The address into TA; a base that is written back gets its new value before the access
    // (an access that faults is finished by its cold code, never begun again).
    if (d.rn == 15) {
        const u32 base = pc + 8;
        EmitConstant(TA, d.immediate ? (d.up ? base + d.imm : base - d.imm) : base);
        if (!d.immediate) {
            const int offset = EmitShiftedOperand(d, pc);
            d.up ? code.ADD(W(TA), W(TA), W(offset)) : code.SUB(W(TA), W(TA), W(offset));
        }
    } else {
        const int rn = Host(d.rn);
        const auto with_offset = [&](int rd) {
            if (d.immediate) {
                EmitAddConstant(rd, rn, d.up ? s64{d.imm} : -s64{d.imm});
            } else {
                const int offset = EmitShiftedOperand(d, pc);
                d.up ? code.ADD(W(rd), W(rn), W(offset)) : code.SUB(W(rd), W(rn), W(offset));
            }
        };
        if (d.pre_index) {
            with_offset(TA);
            if (d.writeback) {
                code.MOV(W(rn), W(TA));
            }
        } else {
            code.MOV(W(TA), W(rn));
            with_offset(rn);
        }
    }
    EmitAccess(load, d.size_log2, d.sign_extend, Host(d.rd), TA);
}

void BlockEmitter::EmitMany(const Decoded& d, u32, bool& loads_pc) {
    const bool load = d.kind == Kind::LoadMany;
    const int count = std::popcount(d.list);
    const int rn = Host(d.rn);
    // The lowest address of the transfer into TE; registers go up from there by number.
    const s32 lowest = d.up ? (d.pre_index ? 4 : 0) : (d.pre_index ? -4 * count : -4 * count + 4);
    EmitAddConstant(TE, rn, lowest);
    if (d.writeback) {
        EmitAddConstant(rn, rn, d.up ? 4 * count : -4 * count);
    }
    int slot = 0;
    for (u8 reg = 0; reg < 16; reg++) {
        if ((d.list & (1u << reg)) == 0) {
            continue;
        }
        EmitAddConstant(TA, TE, 4 * slot++);
        if (reg == 15) {
            // The address the block goes on at: kept in TF until the block's end
            EmitAccess(true, 2, false, TF, TA);
            loads_pc = true;
        } else {
            EmitAccess(load, 2, false, Host(reg), TA);
        }
    }
}

void BlockEmitter::EmitInstruction(const Decoded& d, u32 pc, u8 live) {
    switch (d.kind) {
    case Kind::Alu:
        EmitAlu(d, pc, live);
        break;
    case Kind::MoveWide:
        if (d.alu == 0) {
            EmitConstant(Host(d.rd), d.imm);
        } else {
            // The upper half replaced, the lower kept
            if (d.imm == 0) {
                code.AND(W(Host(d.rd)), W(Host(d.rd)), 0xFFFF);
            } else {
                code.MOVK(W(Host(d.rd)), u64{d.imm} << 16);
            }
        }
        break;
    case Kind::Mul:
    case Kind::MulLong:
        EmitMultiply(d);
        break;
    case Kind::CountZeros:
        code.CLZ(W(Host(d.rd)), W(Host(d.rm)));
        break;
    case Kind::Extend: {
        int from = Host(d.rm);
        if (d.shift_amount != 0) {
            code.ROR(W(TB), W(from), d.shift_amount);
            from = TB;
        }
        const int to = d.rn == 15 ? Host(d.rd) : TB;
        if (d.size_log2 == 0) {
            d.is_signed ? code.SXTB(W(to), W(from)) : code.UXTB(W(to), W(from));
        } else {
            d.is_signed ? code.SXTH(W(to), W(from)) : code.UXTH(W(to), W(from));
        }
        if (d.rn != 15) {
            code.ADD(W(Host(d.rd)), W(Host(d.rn)), W(TB));
        }
        break;
    }
    case Kind::Load:
    case Kind::Store:
        EmitSingle(d, pc);
        break;
    default:
        break;
    }
}

void BlockEmitter::EmitStoreState() {
    for (u8 reg = 0; reg < 14; reg += 2) {
        code.STP(W(Host(reg)), W(Host(reg + 1)), Xstate, REGS + sizeof(u32) * reg);
    }
    code.STR(W(Host(14)), Xstate, REGS + sizeof(u32) * 14);
    code.MRS(X(TC), oaknut::SystemReg::NZCV);
    code.STR(W(TC), Xstate, NZCV_AT);
    EmitCount(2, 1, TA, TB);
}

/// Out of the block to the code at `pc`, the guest's registers and flags still in the host's:
/// straight on into a straight block's live entry. Everything else (the target is the IR
/// path's or not made yet, or time is up) goes through a stub in the cold code that stores
/// the state first.
void BlockEmitter::EmitExitDirect(u32 pc) {
    const IR::LocationDescriptor next{location.SetPC(pc)};
    auto stub = std::make_shared<oaknut::Label>();
    if (config.count_cycles) {
        code.TBNZ(Xticks, 63, *stub); // (the flags are in use: no comparison here)
    }
    const std::ptrdiff_t live_branch = Here();
    code.B(*stub); // patched by the address space (BranchLive)
    result.successors.push_back(next);
    cold.emplace_back([this, pc, next, stub, live_branch] {
        code.l(*stub);
        auto& relocations = result.info.block_relocations[next];
        if (config.link_blocks) {
            relocations.emplace_back(BlockRelocation{live_branch, BlockRelocationType::BranchLive, Here()});
        }
        EmitStoreState();
        oaknut::Label through_dispatcher;
        if (config.link_blocks) {
            if (config.count_cycles) {
                code.CMP(Xticks, 0);
                code.B(LE, through_dispatcher);
            } else {
                code.LDAR(W(TA), Xhalt);
                code.CBNZ(W(TA), through_dispatcher);
            }
            relocations.emplace_back(BlockRelocation{Here(), BlockRelocationType::Branch});
            code.NOP();
        }
        code.l(through_dispatcher);
        EmitConstant(TA, pc);
        code.STR(W(TA), Xstate, REGS + sizeof(u32) * 15);
        Relocate(LinkTarget::ReturnToDispatcher);
    });
}

/// Out of the block to the address in a host register, whose lowest bit says whether the code
/// there is Thumb code. The guest's registers and flags are still in the host's: the table of
/// live entries is looked into right here, and only where it has nothing for that address
/// (or time is up) is the state stored and the dispatcher asked.
void BlockEmitter::EmitExitIndirect(int target) {
    static_assert(offsetof(A32JitState, regs) + 16 * sizeof(u32) == offsetof(A32JitState, upper_location_descriptor));
    const u32 upper_arm = static_cast<u32>(IR::LocationDescriptor{location.SetSingleStepping(false)}.Value() >> 32) & 0xFFFFFFFE;
    // TA: the location as the tables know it, address below and mode bits above
    code.AND(W(TB), W(target), 1);
    EmitConstant(TC, 0xFFFFFFFC);
    code.ORR(W(TC), W(TC), W(TB), LSL, 1);
    code.AND(W(TA), W(target), W(TC));
    EmitConstant(TC, upper_arm);
    code.ORR(W(TB), W(TC), W(TB));
    code.ORR(X(TA), X(TA), X(TB), LSL, 32);

    auto miss = std::make_shared<oaknut::Label>();
    if (config.live_dispatch_bits != 0) {
        if (config.count_cycles) {
            code.TBNZ(Xticks, 63, *miss);
        }
        code.EOR(X(TC), X(TA), X(TA), LSR, 32);
        code.UBFX(X(TC), X(TC), 1, static_cast<int>(config.live_dispatch_bits));
        code.LDR(X(TB), Xstate, offsetof(A32JitState, live_dispatch_table));
        code.ADD(X(TB), X(TB), X(TC), LSL, 4);
        code.LDP(X(TC), X(TB), X(TB));
        code.EOR(X(TC), X(TC), X(TA));
        code.CBNZ(X(TC), *miss);
        code.BR(X(TB));
    } else {
        code.B(*miss);
    }
    cold.emplace_back([this, miss] {
        code.l(*miss);
        code.MOV(X(TD), X(TA));
        EmitStoreState();
        code.STUR(X(TD), Xstate, REGS + sizeof(u32) * 15);
        EmitCount(3, 1, TA, TB);
        if (config.live_dispatch_bits != 0) {
            oaknut::Label checks;
            if (config.count_cycles) {
                code.CMP(Xticks, 0);
                code.B(LE, checks);
            }
            Relocate(LinkTarget::DispatcherLookup);
            code.l(checks);
        }
        Relocate(LinkTarget::ReturnToDispatcher);
    });
}

void BlockEmitter::EmitTerminal(const Decoded* last, u32 last_pc, u32 next_pc) {
    EmitCount(0, ticks, TA, TB);
    if (config.count_cycles && ticks != 0) {
        if (oaknut::AddSubImm::is_valid(ticks)) {
            code.SUB(Xticks, Xticks, ticks);
        } else {
            code.MOV(X(TA), ticks);
            code.SUB(Xticks, Xticks, X(TA));
        }
    }
    if (!last || !last->Transfers()) {
        EmitExitDirect(next_pc);
        return;
    }
    const Decoded& d = *last;
    oaknut::Label not_taken;
    if (d.Conditional()) {
        code.B(static_cast<oaknut::Cond>(d.cond ^ 1), not_taken);
    }
    switch (d.kind) {
    case Kind::Branch:
        EmitExitDirect(d.target);
        break;
    case Kind::Call:
        EmitConstant(Host(14), last_pc + 4);
        EmitExitDirect(d.target);
        break;
    case Kind::BranchReg:
        EmitExitIndirect(Host(d.rm));
        break;
    case Kind::CallReg:
        code.MOV(W(TF), W(Host(d.rm)));
        EmitConstant(Host(14), last_pc + 4);
        EmitExitIndirect(TF);
        break;
    default: { // LDM with r15 in its list
        bool loads_pc = false;
        EmitMany(d, last_pc, loads_pc);
        EmitExitIndirect(TF);
        break;
    }
    }
    if (d.Conditional()) {
        code.l(not_taken);
        EmitExitDirect(last_pc + 4);
    }
}

std::optional<BlockResult> BlockEmitter::Run() {
    // Which instructions the block is made of
    u32 pc = location.PC();
    while (insts.size() < config.most_instructions) {
        const auto word = config.callbacks->MemoryReadCode(pc);
        if (!word) {
            break;
        }
        const Decoded d = Decode(pc, *word);
        if (!Emittable(d)) {
            break;
        }
        insts.push_back(d);
        pcs.push_back(pc);
        ticks += config.callbacks->GetTicksForCode(false, pc, *word);
        pc += 4;
        if (d.Transfers()) {
            break;
        }
    }
    if (insts.empty()) {
        return std::nullopt;
    }
    const u32 next_pc = pc;
    result.source_ranges.emplace_back(location.PC(), next_pc - 1);
    result.guest_instructions = insts.size();

    // The flags needed behind the block, then behind each of its instructions
    const Decoded& tail = insts.back();
    u8 live = 0;
    if (!tail.Transfers()) {
        live = PeekFlagsNeeded(next_pc);
    } else {
        if (tail.kind == Kind::Branch || tail.kind == Kind::Call) {
            live = PeekFlagsNeeded(tail.target);
        } else {
            live = NZCV;
        }
        if (tail.Conditional()) {
            live |= PeekFlagsNeeded(next_pc);
        }
    }
    live_after.resize(insts.size());
    for (size_t i = insts.size(); i-- > 0;) {
        live_after[i] = live;
        live = FlagsBefore(insts[i], live);
    }
    // Two ways in: from the state in memory (the dispatcher, blocks of the IR path), and
    // behind that with everything in the host's registers already (straight blocks).
    result.info.entry_point = code.xptr<CodePtr>();
    for (u8 reg = 0; reg < 14; reg += 2) {
        code.LDP(W(Host(reg)), W(Host(reg + 1)), Xstate, REGS + sizeof(u32) * reg);
    }
    code.LDR(W(Host(14)), Xstate, REGS + sizeof(u32) * 14);
    code.LDR(W(TC), Xstate, NZCV_AT);
    code.MSR(oaknut::SystemReg::NZCV, X(TC));
    result.info.live_entry = Here();

    const bool ends_in_transfer = tail.Transfers();
    const size_t body = ends_in_transfer ? insts.size() - 1 : insts.size();
    for (size_t i = 0; i < body; i++) {
        const Decoded& d = insts[i];
        if (d.kind == Kind::LoadMany || d.kind == Kind::StoreMany) {
            oaknut::Label skip;
            if (d.Conditional()) {
                code.B(static_cast<oaknut::Cond>(d.cond ^ 1), skip);
            }
            bool loads_pc = false;
            EmitMany(d, pcs[i], loads_pc);
            code.l(skip);
            continue;
        }
        oaknut::Label skip;
        if (d.Conditional()) {
            code.B(static_cast<oaknut::Cond>(d.cond ^ 1), skip);
        }
        EmitInstruction(d, pcs[i], live_after[i]);
        code.l(skip);
    }
    EmitTerminal(ends_in_transfer ? &tail : nullptr, pcs.back(), next_pc);
    code.BRK(0);
    for (const auto& piece : cold) {
        piece();
    }
    code.BRK(0);
    result.info.size = code.xptr<CodePtr>() - result.info.entry_point;
    counters[4]++;
    counters[5] += insts.size();
    return std::move(result);
}

} // namespace

bool Startable(A32::LocationDescriptor location) {
    return !location.TFlag() && !location.EFlag() && !location.SingleStepping() && (location.PC() & 3) == 0;
}

std::optional<BlockResult> EmitBlock(oaknut::CodeGenerator& code, const BlockConfig& config,
                                     A32::LocationDescriptor location) {
    if (!Startable(location) || !config.callbacks) {
        return std::nullopt;
    }
    BlockEmitter emitter{code, config, location};
    return emitter.Run();
}

} // namespace Dynarmic::Backend::Arm64::Straight
