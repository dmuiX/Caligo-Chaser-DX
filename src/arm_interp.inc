// SPDX-License-Identifier: MIT
// Pure C++20 ARMv5TE / Thumb-1 (+ common ARMv6 helpers) user-mode interpreter for no-JIT platforms (iOS).
// Included inside src/cpu.inc when CC_INTERP is defined, after g_pt, hostAddr(), rd32/wr32/rdbuf/wrbuf, and onSvc().

namespace arm_interp {

enum : uint32_t {
    FLAG_N = 1u << 31,
    FLAG_Z = 1u << 30,
    FLAG_C = 1u << 29,
    FLAG_V = 1u << 28,
    FLAG_Q = 1u << 27,
    FLAG_T = 1u << 5,
};

struct Cpu {
    uint32_t r[16]{};
    uint32_t cpsr = 0x10;
    bool halted = false;
};

static inline uint32_t ror32(uint32_t v, unsigned s) {
    s &= 31u;
    return s ? (v >> s) | (v << (32u - s)) : v;
}

static inline int32_t sext(uint32_t v, unsigned bits) {
    uint32_t m = 1u << (bits - 1u);
    return (int32_t)((v ^ m) - m);
}

static inline bool condPass(uint32_t cond, uint32_t cpsr) {
    switch (cond) {
    case 0x0: return (cpsr & FLAG_Z) != 0;                                                         // EQ
    case 0x1: return (cpsr & FLAG_Z) == 0;                                                         // NE
    case 0x2: return (cpsr & FLAG_C) != 0;                                                         // CS/HS
    case 0x3: return (cpsr & FLAG_C) == 0;                                                         // CC/LO
    case 0x4: return (cpsr & FLAG_N) != 0;                                                         // MI
    case 0x5: return (cpsr & FLAG_N) == 0;                                                         // PL
    case 0x6: return (cpsr & FLAG_V) != 0;                                                         // VS
    case 0x7: return (cpsr & FLAG_V) == 0;                                                         // VC
    case 0x8: return (cpsr & (FLAG_C | FLAG_Z)) == FLAG_C;                                         // HI
    case 0x9: return (cpsr & FLAG_C) == 0 || (cpsr & FLAG_Z) != 0;                                 // LS
    case 0xA: return (((cpsr >> 31) ^ (cpsr >> 28)) & 1u) == 0;                                    // GE
    case 0xB: return (((cpsr >> 31) ^ (cpsr >> 28)) & 1u) != 0;                                    // LT
    case 0xC: return (cpsr & FLAG_Z) == 0 && ((((cpsr >> 31) ^ (cpsr >> 28)) & 1u) == 0);          // GT
    case 0xD: return (cpsr & FLAG_Z) != 0 || ((((cpsr >> 31) ^ (cpsr >> 28)) & 1u) != 0);          // LE
    case 0xE: return true;                                                                         // AL
    default:  return false;
    }
}

static inline void setNZ(uint32_t& cpsr, uint32_t v) {
    cpsr = (cpsr & ~(FLAG_N | FLAG_Z)) | (v & FLAG_N) | (v == 0 ? FLAG_Z : 0u);
}

static inline void setNZC(uint32_t& cpsr, uint32_t v, bool c) {
    cpsr = (cpsr & ~(FLAG_N | FLAG_Z | FLAG_C)) | (v & FLAG_N) | (v == 0 ? FLAG_Z : 0u) | (c ? FLAG_C : 0u);
}

static inline uint32_t addWithFlags(uint32_t& cpsr, uint32_t a, uint32_t b, uint32_t cin, bool setFlags) {
    uint64_t sum = (uint64_t)a + (uint64_t)b + (uint64_t)cin;
    uint32_t res = (uint32_t)sum;
    if (setFlags) {
        bool c = (sum >> 32) != 0;
        bool v = ((~(a ^ b) & (a ^ res)) >> 31) != 0;
        cpsr = (cpsr & ~(FLAG_N | FLAG_Z | FLAG_C | FLAG_V))
             | (res & FLAG_N) | (res == 0 ? FLAG_Z : 0u) | (c ? FLAG_C : 0u) | (v ? FLAG_V : 0u);
    }
    return res;
}

static inline uint32_t subWithFlags(uint32_t& cpsr, uint32_t a, uint32_t b, uint32_t cin, bool setFlags) {
    // ARM SUB is a + ~b + 1; SBC is a + ~b + C
    return addWithFlags(cpsr, a, ~b, cin, setFlags);
}

static inline int32_t satAdd32(int32_t a, int32_t b, bool& sat) {
    int64_t s = (int64_t)a + (int64_t)b;
    if (s > INT32_MAX) { sat = true; return INT32_MAX; }
    if (s < INT32_MIN) { sat = true; return INT32_MIN; }
    return (int32_t)s;
}

static inline int32_t satSub32(int32_t a, int32_t b, bool& sat) {
    int64_t s = (int64_t)a - (int64_t)b;
    if (s > INT32_MAX) { sat = true; return INT32_MAX; }
    if (s < INT32_MIN) { sat = true; return INT32_MIN; }
    return (int32_t)s;
}

static inline uint8_t memRd8(uint32_t a) {
    uint8_t* p = hostAddr(a);
    if (p) return *p;
    badAccess("read", a, 1);
}

static inline uint16_t memRd16(uint32_t a) {
    uint16_t v;
    uint8_t* p = hostAddr(a);
    if (p && (a & 0xfffu) <= 4094u) { memcpy(&v, p, 2); return v; }
    rdbuf(a, &v, 2);
    return v;
}

static inline uint32_t memRd32(uint32_t a) {
    uint32_t v;
    uint8_t* p = hostAddr(a);
    if (p && (a & 0xfffu) <= 4092u) { memcpy(&v, p, 4); return v; }
    rdbuf(a, &v, 4);
    return v;
}

static inline void memWr8(uint32_t a, uint8_t v) {
    uint8_t* p = hostAddr(a);
    if (p) { *p = v; return; }
    badAccess("write", a, 1);
}

static inline void memWr16(uint32_t a, uint16_t v) {
    uint8_t* p = hostAddr(a);
    if (p && (a & 0xfffu) <= 4094u) { memcpy(p, &v, 2); return; }
    wrbuf(a, &v, 2);
}

static inline void memWr32(uint32_t a, uint32_t v) {
    uint8_t* p = hostAddr(a);
    if (p && (a & 0xfffu) <= 4092u) { memcpy(p, &v, 4); return; }
    wrbuf(a, &v, 4);
}

static inline void branchInterwork(Cpu& cpu, uint32_t target) {
    if (target & 1u) {
        cpu.cpsr |= FLAG_T;
        cpu.r[15] = target & ~1u;
    } else {
        cpu.cpsr &= ~FLAG_T;
        cpu.r[15] = target & ~3u;
    }
}

static inline uint32_t shiftImm(uint32_t val, uint32_t type, uint32_t imm5, bool oldC, bool& outC) {
    outC = oldC;
    switch (type) {
    case 0: // LSL
        if (imm5 == 0) return val;
        outC = ((val >> (32u - imm5)) & 1u) != 0;
        return val << imm5;
    case 1: // LSR
        if (imm5 == 0) { outC = (val >> 31) != 0; return 0; }
        outC = ((val >> (imm5 - 1u)) & 1u) != 0;
        return val >> imm5;
    case 2: // ASR
        if (imm5 == 0) { outC = (val >> 31) != 0; return outC ? 0xffffffffu : 0u; }
        outC = ((val >> (imm5 - 1u)) & 1u) != 0;
        return (uint32_t)((int32_t)val >> imm5);
    default: // ROR / RRX
        if (imm5 == 0) {
            outC = (val & 1u) != 0;
            return (oldC ? 0x80000000u : 0u) | (val >> 1);
        }
        outC = ((val >> (imm5 - 1u)) & 1u) != 0;
        return ror32(val, imm5);
    }
}

static inline uint32_t shiftReg(uint32_t val, uint32_t type, uint32_t sh, bool oldC, bool& outC) {
    outC = oldC;
    sh &= 0xffu;
    if (sh == 0) return val;
    switch (type) {
    case 0: // LSL
        if (sh < 32u) { outC = ((val >> (32u - sh)) & 1u) != 0; return val << sh; }
        if (sh == 32u) { outC = (val & 1u) != 0; return 0; }
        outC = false; return 0;
    case 1: // LSR
        if (sh < 32u) { outC = ((val >> (sh - 1u)) & 1u) != 0; return val >> sh; }
        if (sh == 32u) { outC = (val >> 31) != 0; return 0; }
        outC = false; return 0;
    case 2: // ASR
        if (sh < 32u) { outC = ((val >> (sh - 1u)) & 1u) != 0; return (uint32_t)((int32_t)val >> sh); }
        outC = (val >> 31) != 0;
        return outC ? 0xffffffffu : 0u;
    default: // ROR
        if ((sh & 31u) == 0) { outC = (val >> 31) != 0; return val; }
        outC = ((val >> ((sh & 31u) - 1u)) & 1u) != 0;
        return ror32(val, sh & 31u);
    }
}

static inline void execArm(Cpu& cpu, uint32_t pc, uint32_t insn) {
    uint32_t cond = insn >> 28;
    if (cond == 0xFu) {
        // Unconditional ARMv5+ instructions
        if ((insn & 0x0e000000u) == 0x0a000000u) {
            // BLX imm
            int32_t off = sext(insn & 0x00ffffffu, 24) * 4 + (int32_t)(((insn >> 24) & 1u) * 2u);
            cpu.r[14] = pc + 4u;
            cpu.cpsr |= FLAG_T;
            cpu.r[15] = (uint32_t)((int32_t)(pc + 8u) + off);
            return;
        }
        // PLD / DMB / DSB / ISB / CPS / etc. -> NOP in user mode
        cpu.r[15] = pc + 4u;
        return;
    }
    if (cond != 0xEu && !condPass(cond, cpu.cpsr)) {
        cpu.r[15] = pc + 4u;
        return;
    }

    auto rdReg = [&](uint32_t idx, uint32_t pcOff = 8u) -> uint32_t {
        return idx == 15u ? pc + pcOff : cpu.r[idx];
    };

    uint32_t op1 = (insn >> 25) & 7u;

    // 1) Branch / Branch with Link (op1 == 5)
    if (op1 == 5u) {
        if (insn & (1u << 24)) cpu.r[14] = pc + 4u;
        int32_t off = sext(insn & 0x00ffffffu, 24) * 4;
        cpu.r[15] = (uint32_t)((int32_t)(pc + 8u) + off);
        return;
    }

    // 2) SWI / SVC (op1 == 7, bit 24 == 1)
    if ((insn & 0x0f000000u) == 0x0f000000u) {
        cpu.r[15] = pc + 4u;
        onSvc(insn & 0x00ffffffu);
        return;
    }

    // 3) Block data transfer LDM / STM (op1 == 4)
    if (op1 == 4u) {
        uint32_t rn = (insn >> 16) & 15u;
        uint32_t list = insn & 0xffffu;
        bool P = (insn >> 24) & 1u;
        bool U = (insn >> 23) & 1u;
        bool W = (insn >> 21) & 1u;
        bool L = (insn >> 20) & 1u;
        uint32_t cnt = (uint32_t)__builtin_popcount(list);
        uint32_t base = rdReg(rn);
        uint32_t wb = U ? base + cnt * 4u : base - cnt * 4u;
        uint32_t addr = U ? (P ? base + 4u : base) : (P ? wb : wb + 4u);
        cpu.r[15] = pc + 4u;
        if (L) {
            if (W && !(list & (1u << rn))) cpu.r[rn] = wb;
            for (uint32_t i = 0; i < 16u; i++) {
                if (!(list & (1u << i))) continue;
                uint32_t v = memRd32(addr);
                addr += 4u;
                if (i == 15u) branchInterwork(cpu, v);
                else cpu.r[i] = v;
            }
        } else {
            for (uint32_t i = 0; i < 16u; i++) {
                if (!(list & (1u << i))) continue;
                uint32_t v = (i == 15u) ? (pc + 8u) : cpu.r[i];
                memWr32(addr, v);
                addr += 4u;
            }
            if (W) cpu.r[rn] = wb;
        }
        return;
    }

    // 4) Single Data Transfer LDR / STR / LDRB / STRB (op1 == 2 or (op1 == 3 && bit4 == 0))
    if (op1 == 2u || (op1 == 3u && ((insn & 0x10u) == 0))) {
        bool P = (insn >> 24) & 1u;
        bool U = (insn >> 23) & 1u;
        bool B = (insn >> 22) & 1u;
        bool W = (insn >> 21) & 1u;
        bool L = (insn >> 20) & 1u;
        uint32_t rn = (insn >> 16) & 15u;
        uint32_t rd = (insn >> 12) & 15u;
        uint32_t off;
        if (op1 == 2u) {
            off = insn & 0xfffu;
        } else {
            bool dummyC = false;
            off = shiftImm(rdReg(insn & 15u), (insn >> 5) & 3u, (insn >> 7) & 31u, (cpu.cpsr & FLAG_C) != 0, dummyC);
        }
        uint32_t base = rdReg(rn);
        uint32_t ea = U ? base + off : base - off;
        uint32_t addr = P ? ea : base;
        cpu.r[15] = pc + 4u;
        if (L) {
            uint32_t v = B ? (uint32_t)memRd8(addr) : memRd32(addr);
            if ((!P || W) && rn != rd) cpu.r[rn] = ea;
            if (rd == 15u) branchInterwork(cpu, v);
            else cpu.r[rd] = v;
        } else {
            uint32_t v = (rd == 15u) ? (pc + 8u) : cpu.r[rd];
            if (B) memWr8(addr, (uint8_t)v);
            else memWr32(addr, v);
            if (!P || W) cpu.r[rn] = ea;
        }
        return;
    }

    // 5) Media instructions (op1 == 3 && bit4 == 1): UXTB/UXTH/SXTB/SXTH/REV/UBFX/SBFX/BFI/BFC
    if (op1 == 3u && (insn & 0x10u)) {
        uint32_t rd = (insn >> 12) & 15u;
        uint32_t rn = (insn >> 16) & 15u;
        uint32_t rm = insn & 15u;
        cpu.r[15] = pc + 4u;
        if ((insn & 0x0fb000f0u) == 0x06a00070u) {
            // SXT/UXT family
            uint32_t rot = ((insn >> 10) & 3u) * 8u;
            uint32_t v = ror32(rdReg(rm), rot);
            uint32_t op = (insn >> 20) & 7u;
            uint32_t ext = 0;
            if (op == 2u) ext = (uint32_t)(int32_t)(int8_t)v;        // SXTB
            else if (op == 3u) ext = (uint32_t)(int32_t)(int16_t)v;  // SXTH
            else if (op == 6u) ext = v & 0xffu;                      // UXTB
            else if (op == 7u) ext = v & 0xffffu;                    // UXTH
            cpu.r[rd] = (rn == 15u) ? ext : (rdReg(rn) + ext);
            return;
        }
        if ((insn & 0x0ff00ff0u) == 0x06b00f30u) { // REV
            cpu.r[rd] = __builtin_bswap32(rdReg(rm)); return;
        }
        if ((insn & 0x0ff00ff0u) == 0x06b00fb0u) { // REV16
            uint32_t v = rdReg(rm);
            cpu.r[rd] = ((v & 0x00ff00ffu) << 8) | ((v & 0xff00ff00u) >> 8); return;
        }
        if ((insn & 0x0ff00ff0u) == 0x06f00fb0u) { // REVSH
            uint32_t v = rdReg(rm);
            uint16_t s = (uint16_t)(((v & 0xffu) << 8) | ((v >> 8) & 0xffu));
            cpu.r[rd] = (uint32_t)(int32_t)(int16_t)s; return;
        }
        if ((insn & 0x0fa00070u) == 0x07a00050u) { // SBFX / UBFX
            uint32_t lsb = (insn >> 7) & 31u;
            uint32_t width = ((insn >> 16) & 31u) + 1u;
            uint32_t v = rdReg(rm) >> lsb;
            uint32_t mask = width >= 32u ? 0xffffffffu : ((1u << width) - 1u);
            v &= mask;
            if (!(insn & (1u << 22))) v = (uint32_t)sext(v, width);
            cpu.r[rd] = v; return;
        }
        if ((insn & 0x0fe00070u) == 0x07c00010u) { // BFI / BFC
            uint32_t lsb = (insn >> 7) & 31u;
            uint32_t msb = (insn >> 16) & 31u;
            uint32_t width = msb - lsb + 1u;
            uint32_t mask = (width >= 32u ? 0xffffffffu : ((1u << width) - 1u)) << lsb;
            uint32_t src = (rm == 15u) ? 0u : (rdReg(rm) << lsb);
            cpu.r[rd] = (cpu.r[rd] & ~mask) | (src & mask); return;
        }
        fprintf(stderr, "arm_interp: unhandled media insn 0x%08x at pc=0x%x (lib+0x%x)\n", insn, pc, pc - LIB_BASE);
        exit(2);
    }

    // 6) op1 == 0: Multiply, SWP, Halfword/Signed/Doubleword, BX/BLX, CLZ, QADD/QSUB, DSP mul, MRS/MSR, Data Processing (reg)
    if (op1 == 0u) {
        // BX / BLX (register)
        if ((insn & 0x0ffffff0u) == 0x012fff10u) {
            branchInterwork(cpu, rdReg(insn & 15u));
            return;
        }
        if ((insn & 0x0ffffff0u) == 0x012fff30u) {
            uint32_t target = rdReg(insn & 15u);
            cpu.r[14] = pc + 4u;
            branchInterwork(cpu, target);
            return;
        }
        // CLZ
        if ((insn & 0x0fff0ff0u) == 0x016f0f10u) {
            uint32_t v = rdReg(insn & 15u);
            cpu.r[(insn >> 12) & 15u] = v ? (uint32_t)__builtin_clz(v) : 32u;
            cpu.r[15] = pc + 4u;
            return;
        }
        // Saturating arithmetic: QADD, QSUB, QDADD, QDSUB
        if ((insn & 0x0f900ff0u) == 0x01000050u) {
            uint32_t op = (insn >> 21) & 3u;
            int32_t rm = (int32_t)rdReg(insn & 15u);
            int32_t rn = (int32_t)rdReg((insn >> 16) & 15u);
            bool sat = false;
            int32_t r2 = (op >= 2u) ? satAdd32(rn, rn, sat) : rn;
            int32_t res = (op & 1u) ? satSub32(rm, r2, sat) : satAdd32(rm, r2, sat);
            cpu.r[(insn >> 12) & 15u] = (uint32_t)res;
            if (sat) cpu.cpsr |= FLAG_Q;
            cpu.r[15] = pc + 4u;
            return;
        }
        // ARMv5TE DSP multiplies: SMLAxy, SMLAWy, SMULWy, SMLALxy, SMULxy
        if ((insn & 0x0f900090u) == 0x01000080u) {
            uint32_t op = (insn >> 21) & 3u;
            uint32_t rd = (insn >> 16) & 15u;
            uint32_t rn = (insn >> 12) & 15u;
            uint32_t rs = (insn >> 8) & 15u;
            uint32_t rm = insn & 15u;
            bool x = (insn >> 5) & 1u;
            bool y = (insn >> 6) & 1u;
            int32_t a = (int16_t)(x ? (cpu.r[rm] >> 16) : (cpu.r[rm] & 0xffffu));
            int32_t b = (int16_t)(y ? (cpu.r[rs] >> 16) : (cpu.r[rs] & 0xffffu));
            cpu.r[15] = pc + 4u;
            if (op == 0u) { // SMLAxy
                bool sat = false;
                int32_t res = satAdd32(a * b, (int32_t)cpu.r[rn], sat);
                cpu.r[rd] = (uint32_t)res;
                if (sat) cpu.cpsr |= FLAG_Q;
            } else if (op == 1u) { // SMLAWy / SMULWy
                int32_t prod = (int32_t)(((int64_t)(int32_t)cpu.r[rm] * (int64_t)b) >> 16);
                if (x) {
                    cpu.r[rd] = (uint32_t)prod;
                } else {
                    bool sat = false;
                    cpu.r[rd] = (uint32_t)satAdd32(prod, (int32_t)cpu.r[rn], sat);
                    if (sat) cpu.cpsr |= FLAG_Q;
                }
            } else if (op == 2u) { // SMLALxy
                int64_t acc = (int64_t)(((uint64_t)cpu.r[rd] << 32) | cpu.r[rn]) + (int64_t)(a * b);
                cpu.r[rn] = (uint32_t)acc;
                cpu.r[rd] = (uint32_t)((uint64_t)acc >> 32);
            } else { // SMULxy
                cpu.r[rd] = (uint32_t)(a * b);
            }
            return;
        }
        // Multiply / Multiply-Long / SWP (bits 7..4 == 1001)
        if ((insn & 0x000000f0u) == 0x00000090u) {
            if ((insn & 0x0fb00ff0u) == 0x01000090u) {
                // SWP / SWPB
                bool B = (insn >> 22) & 1u;
                uint32_t addr = cpu.r[(insn >> 16) & 15u];
                uint32_t rd = (insn >> 12) & 15u;
                uint32_t rm = insn & 15u;
                if (B) { uint8_t old = memRd8(addr); memWr8(addr, (uint8_t)cpu.r[rm]); cpu.r[rd] = old; }
                else { uint32_t old = memRd32(addr); memWr32(addr, cpu.r[rm]); cpu.r[rd] = old; }
                cpu.r[15] = pc + 4u;
                return;
            }
            if ((insn & 0x0fc000f0u) == 0x00000090u) {
                // MUL / MLA
                bool A = (insn >> 21) & 1u;
                bool S = (insn >> 20) & 1u;
                uint32_t rd = (insn >> 16) & 15u;
                uint32_t rn = (insn >> 12) & 15u;
                uint32_t rs = (insn >> 8) & 15u;
                uint32_t rm = insn & 15u;
                uint32_t res = cpu.r[rm] * cpu.r[rs] + (A ? cpu.r[rn] : 0u);
                cpu.r[rd] = res;
                if (S) setNZ(cpu.cpsr, res);
                cpu.r[15] = pc + 4u;
                return;
            }
            if ((insn & 0x0f8000f0u) == 0x00800090u) {
                // UMULL / UMLAL / SMULL / SMLAL
                bool sg = (insn >> 22) & 1u;
                bool A = (insn >> 21) & 1u;
                bool S = (insn >> 20) & 1u;
                uint32_t rdHi = (insn >> 16) & 15u;
                uint32_t rdLo = (insn >> 12) & 15u;
                uint32_t rs = (insn >> 8) & 15u;
                uint32_t rm = insn & 15u;
                uint64_t acc = A ? (((uint64_t)cpu.r[rdHi] << 32) | cpu.r[rdLo]) : 0ull;
                uint64_t res = sg
                    ? (uint64_t)((int64_t)(int32_t)cpu.r[rm] * (int64_t)(int32_t)cpu.r[rs] + (int64_t)acc)
                    : ((uint64_t)cpu.r[rm] * (uint64_t)cpu.r[rs] + acc);
                cpu.r[rdLo] = (uint32_t)res;
                cpu.r[rdHi] = (uint32_t)(res >> 32);
                if (S) {
                    cpu.cpsr = (cpu.cpsr & ~(FLAG_N | FLAG_Z))
                             | ((res >> 63) ? FLAG_N : 0u) | (res == 0 ? FLAG_Z : 0u);
                }
                cpu.r[15] = pc + 4u;
                return;
            }
        }
        // Halfword / Signed Byte / Doubleword Data Transfer (bits 7 & 4 == 1, bits 6..5 != 00)
        if ((insn & 0x00000090u) == 0x00000090u && ((insn >> 5) & 3u) != 0u) {
            bool P = (insn >> 24) & 1u;
            bool U = (insn >> 23) & 1u;
            bool I = (insn >> 22) & 1u;
            bool W = (insn >> 21) & 1u;
            bool L = (insn >> 20) & 1u;
            uint32_t rn = (insn >> 16) & 15u;
            uint32_t rd = (insn >> 12) & 15u;
            uint32_t sh = (insn >> 5) & 3u;
            uint32_t off = I ? (((insn >> 4) & 0xf0u) | (insn & 0x0fu)) : rdReg(insn & 15u);
            uint32_t base = rdReg(rn);
            uint32_t ea = U ? base + off : base - off;
            uint32_t addr = P ? ea : base;
            cpu.r[15] = pc + 4u;
            if (!L && sh == 1u) { // STRH
                memWr16(addr, (uint16_t)rdReg(rd));
                if (!P || W) cpu.r[rn] = ea;
            } else if (!L && sh == 2u) { // LDRD
                uint32_t lo = memRd32(addr), hi = memRd32(addr + 4u);
                if ((!P || W) && rn != rd && rn != rd + 1u) cpu.r[rn] = ea;
                cpu.r[rd] = lo; cpu.r[rd + 1u] = hi;
            } else if (!L && sh == 3u) { // STRD
                memWr32(addr, cpu.r[rd]);
                memWr32(addr + 4u, cpu.r[rd + 1u]);
                if (!P || W) cpu.r[rn] = ea;
            } else if (L) {
                uint32_t v = 0;
                if (sh == 1u) v = memRd16(addr);                             // LDRH
                else if (sh == 2u) v = (uint32_t)(int32_t)(int8_t)memRd8(addr);   // LDRSB
                else v = (uint32_t)(int32_t)(int16_t)memRd16(addr);               // LDRSH
                if ((!P || W) && rn != rd) cpu.r[rn] = ea;
                if (rd == 15u) branchInterwork(cpu, v);
                else cpu.r[rd] = v;
            }
            return;
        }
        // MRS / MSR (reg)
        if ((insn & 0x0fbf0fffu) == 0x010f0000u) { // MRS Rd, CPSR
            cpu.r[(insn >> 12) & 15u] = cpu.cpsr;
            cpu.r[15] = pc + 4u;
            return;
        }
        if ((insn & 0x0fb0fff0u) == 0x0120f000u) { // MSR CPSR_f, Rm
            if (insn & (1u << 19)) cpu.cpsr = (cpu.cpsr & 0x07ffffffu) | (cpu.r[insn & 15u] & 0xf8000000u);
            cpu.r[15] = pc + 4u;
            return;
        }
    }

    // 7) op1 == 1: MOVW / MOVT (ARMv7) or MSR imm or Data Processing (imm)
    if (op1 == 1u) {
        if ((insn & 0x0fb00000u) == 0x03000000u) {
            uint32_t rd = (insn >> 12) & 15u;
            uint32_t imm16 = ((insn >> 4) & 0xf000u) | (insn & 0x0fffu);
            if (insn & (1u << 22)) cpu.r[rd] = (cpu.r[rd] & 0x0000ffffu) | (imm16 << 16); // MOVT
            else cpu.r[rd] = imm16;                                                        // MOVW
            cpu.r[15] = pc + 4u;
            return;
        }
        if ((insn & 0x0fb0f000u) == 0x0320f000u) { // MSR CPSR_f, #imm (and NOP/hints)
            if (insn & (1u << 19)) {
                uint32_t imm = ror32(insn & 0xffu, ((insn >> 8) & 15u) * 2u);
                cpu.cpsr = (cpu.cpsr & 0x07ffffffu) | (imm & 0xf8000000u);
            }
            cpu.r[15] = pc + 4u;
            return;
        }
    }

    // 8) Data Processing (op1 == 0 or op1 == 1)
    if (op1 <= 1u) {
        uint32_t opcode = (insn >> 21) & 15u;
        bool S = (insn >> 20) & 1u;
        uint32_t rn = (insn >> 16) & 15u;
        uint32_t rd = (insn >> 12) & 15u;
        bool oldC = (cpu.cpsr & FLAG_C) != 0;
        bool shC = oldC;
        uint32_t op2;
        uint32_t a;
        if (op1 == 1u) {
            uint32_t rot = ((insn >> 8) & 15u) * 2u;
            op2 = ror32(insn & 0xffu, rot);
            if (rot != 0u) shC = (op2 >> 31) != 0;
            a = rdReg(rn, 8u);
        } else if (insn & 0x10u) {
            uint32_t rs = (insn >> 8) & 15u;
            op2 = shiftReg(rdReg(insn & 15u, 12u), (insn >> 5) & 3u, rdReg(rs, 12u), oldC, shC);
            a = rdReg(rn, 12u);
        } else {
            op2 = shiftImm(rdReg(insn & 15u, 8u), (insn >> 5) & 3u, (insn >> 7) & 31u, oldC, shC);
            a = rdReg(rn, 8u);
        }

        uint32_t res = 0;
        bool writeRd = true;
        switch (opcode) {
        case 0x0: res = a & op2; if (S) setNZC(cpu.cpsr, res, shC); break;                    // AND
        case 0x1: res = a ^ op2; if (S) setNZC(cpu.cpsr, res, shC); break;                    // EOR
        case 0x2: res = subWithFlags(cpu.cpsr, a, op2, 1u, S); break;                         // SUB
        case 0x3: res = subWithFlags(cpu.cpsr, op2, a, 1u, S); break;                         // RSB
        case 0x4: res = addWithFlags(cpu.cpsr, a, op2, 0u, S); break;                         // ADD
        case 0x5: res = addWithFlags(cpu.cpsr, a, op2, oldC ? 1u : 0u, S); break;             // ADC
        case 0x6: res = subWithFlags(cpu.cpsr, a, op2, oldC ? 1u : 0u, S); break;             // SBC
        case 0x7: res = subWithFlags(cpu.cpsr, op2, a, oldC ? 1u : 0u, S); break;             // RSC
        case 0x8: res = a & op2; setNZC(cpu.cpsr, res, shC); writeRd = false; break;          // TST
        case 0x9: res = a ^ op2; setNZC(cpu.cpsr, res, shC); writeRd = false; break;          // TEQ
        case 0xA: subWithFlags(cpu.cpsr, a, op2, 1u, true); writeRd = false; break;           // CMP
        case 0xB: addWithFlags(cpu.cpsr, a, op2, 0u, true); writeRd = false; break;           // CMN
        case 0xC: res = a | op2; if (S) setNZC(cpu.cpsr, res, shC); break;                    // ORR
        case 0xD: res = op2; if (S) setNZC(cpu.cpsr, res, shC); break;                        // MOV
        case 0xE: res = a & ~op2; if (S) setNZC(cpu.cpsr, res, shC); break;                   // BIC
        case 0xF: res = ~op2; if (S) setNZC(cpu.cpsr, res, shC); break;                       // MVN
        }
        cpu.r[15] = pc + 4u;
        if (writeRd) {
            if (rd == 15u) cpu.r[15] = res & ~3u;
            else cpu.r[rd] = res;
        }
        return;
    }

    fprintf(stderr, "arm_interp: unhandled ARM insn 0x%08x at pc=0x%x (lib+0x%x)\n", insn, pc, pc - LIB_BASE);
    exit(2);
}

static inline void execThumb(Cpu& cpu, uint32_t pc, uint16_t insn) {
    uint32_t top5 = insn >> 11;
    cpu.r[15] = pc + 2u;

    switch (top5) {
    case 0x00: case 0x01: case 0x02: { // LSL / LSR / ASR imm5
        uint32_t rd = insn & 7u, rm = (insn >> 3) & 7u, imm5 = (insn >> 6) & 31u;
        bool c = (cpu.cpsr & FLAG_C) != 0;
        uint32_t res = shiftImm(cpu.r[rm], top5, imm5, c, c);
        cpu.r[rd] = res;
        setNZC(cpu.cpsr, res, c);
        return;
    }
    case 0x03: { // ADD / SUB reg or imm3
        uint32_t rd = insn & 7u, rn = (insn >> 3) & 7u, rm = (insn >> 6) & 7u;
        uint32_t op2 = (insn & (1u << 10)) ? rm : cpu.r[rm];
        cpu.r[rd] = (insn & (1u << 9))
            ? subWithFlags(cpu.cpsr, cpu.r[rn], op2, 1u, true)
            : addWithFlags(cpu.cpsr, cpu.r[rn], op2, 0u, true);
        return;
    }
    case 0x04: { // MOV Rd, #imm8
        uint32_t rd = (insn >> 8) & 7u, imm = insn & 0xffu;
        cpu.r[rd] = imm; setNZ(cpu.cpsr, imm); return;
    }
    case 0x05: { // CMP Rn, #imm8
        subWithFlags(cpu.cpsr, cpu.r[(insn >> 8) & 7u], insn & 0xffu, 1u, true); return;
    }
    case 0x06: { // ADD Rd, #imm8
        uint32_t rd = (insn >> 8) & 7u;
        cpu.r[rd] = addWithFlags(cpu.cpsr, cpu.r[rd], insn & 0xffu, 0u, true); return;
    }
    case 0x07: { // SUB Rd, #imm8
        uint32_t rd = (insn >> 8) & 7u;
        cpu.r[rd] = subWithFlags(cpu.cpsr, cpu.r[rd], insn & 0xffu, 1u, true); return;
    }
    case 0x08: { // ALU ops (0x4000..0x43FF) & Hi-reg/BX/BLX (0x4400..0x47FF)
        if ((insn & 0x0400u) == 0) {
            uint32_t op = (insn >> 6) & 15u;
            uint32_t rd = insn & 7u, rm = (insn >> 3) & 7u;
            uint32_t a = cpu.r[rd], b = cpu.r[rm];
            bool oldC = (cpu.cpsr & FLAG_C) != 0, c = oldC;
            switch (op) {
            case 0x0: cpu.r[rd] = a & b; setNZ(cpu.cpsr, cpu.r[rd]); break;                                  // AND
            case 0x1: cpu.r[rd] = a ^ b; setNZ(cpu.cpsr, cpu.r[rd]); break;                                  // EOR
            case 0x2: cpu.r[rd] = shiftReg(a, 0, b, oldC, c); setNZC(cpu.cpsr, cpu.r[rd], c); break;         // LSL
            case 0x3: cpu.r[rd] = shiftReg(a, 1, b, oldC, c); setNZC(cpu.cpsr, cpu.r[rd], c); break;         // LSR
            case 0x4: cpu.r[rd] = shiftReg(a, 2, b, oldC, c); setNZC(cpu.cpsr, cpu.r[rd], c); break;         // ASR
            case 0x5: cpu.r[rd] = addWithFlags(cpu.cpsr, a, b, oldC ? 1u : 0u, true); break;                 // ADC
            case 0x6: cpu.r[rd] = subWithFlags(cpu.cpsr, a, b, oldC ? 1u : 0u, true); break;                 // SBC
            case 0x7: cpu.r[rd] = shiftReg(a, 3, b, oldC, c); setNZC(cpu.cpsr, cpu.r[rd], c); break;         // ROR
            case 0x8: setNZ(cpu.cpsr, a & b); break;                                                         // TST
            case 0x9: cpu.r[rd] = subWithFlags(cpu.cpsr, 0u, b, 1u, true); break;                            // NEG
            case 0xA: subWithFlags(cpu.cpsr, a, b, 1u, true); break;                                         // CMP
            case 0xB: addWithFlags(cpu.cpsr, a, b, 0u, true); break;                                         // CMN
            case 0xC: cpu.r[rd] = a | b; setNZ(cpu.cpsr, cpu.r[rd]); break;                                  // ORR
            case 0xD: cpu.r[rd] = a * b; setNZ(cpu.cpsr, cpu.r[rd]); break;                                  // MUL
            case 0xE: cpu.r[rd] = a & ~b; setNZ(cpu.cpsr, cpu.r[rd]); break;                                 // BIC
            case 0xF: cpu.r[rd] = ~b; setNZ(cpu.cpsr, cpu.r[rd]); break;                                     // MVN
            }
            return;
        }
        uint32_t op = (insn >> 8) & 3u;
        uint32_t rd = (insn & 7u) | ((insn >> 4) & 8u);
        uint32_t rm = (insn >> 3) & 15u;
        uint32_t vm = (rm == 15u) ? (pc + 4u) : cpu.r[rm];
        uint32_t vd = (rd == 15u) ? (pc + 4u) : cpu.r[rd];
        if (op == 0u) { // ADD (hi)
            uint32_t res = vd + vm;
            if (rd == 15u) cpu.r[15] = res & ~1u; else cpu.r[rd] = res;
        } else if (op == 1u) { // CMP (hi)
            subWithFlags(cpu.cpsr, vd, vm, 1u, true);
        } else if (op == 2u) { // MOV (hi)
            if (rd == 15u) cpu.r[15] = vm & ~1u; else cpu.r[rd] = vm;
        } else { // BX / BLX
            if (insn & (1u << 7)) cpu.r[14] = (pc + 2u) | 1u;
            branchInterwork(cpu, vm);
        }
        return;
    }
    case 0x09: { // LDR Rd, [PC, #imm8*4]
        uint32_t addr = ((pc + 4u) & ~3u) + ((insn & 0xffu) << 2);
        cpu.r[(insn >> 8) & 7u] = memRd32(addr);
        return;
    }
    case 0x0A: case 0x0B: { // Load/store register offset
        uint32_t rd = insn & 7u, rn = (insn >> 3) & 7u, rm = (insn >> 6) & 7u;
        uint32_t addr = cpu.r[rn] + cpu.r[rm];
        switch ((insn >> 9) & 7u) {
        case 0: memWr32(addr, cpu.r[rd]); break;                                  // STR
        case 1: memWr16(addr, (uint16_t)cpu.r[rd]); break;                        // STRH
        case 2: memWr8(addr, (uint8_t)cpu.r[rd]); break;                          // STRB
        case 3: cpu.r[rd] = (uint32_t)(int32_t)(int8_t)memRd8(addr); break;       // LDRSB
        case 4: cpu.r[rd] = memRd32(addr); break;                                 // LDR
        case 5: cpu.r[rd] = memRd16(addr); break;                                 // LDRH
        case 6: cpu.r[rd] = memRd8(addr); break;                                  // LDRB
        case 7: cpu.r[rd] = (uint32_t)(int32_t)(int16_t)memRd16(addr); break;     // LDRSH
        }
        return;
    }
    case 0x0C: { // STR Rd, [Rn, #imm5*4]
        memWr32(cpu.r[(insn >> 3) & 7u] + (((insn >> 6) & 31u) << 2), cpu.r[insn & 7u]); return;
    }
    case 0x0D: { // LDR Rd, [Rn, #imm5*4]
        cpu.r[insn & 7u] = memRd32(cpu.r[(insn >> 3) & 7u] + (((insn >> 6) & 31u) << 2)); return;
    }
    case 0x0E: { // STRB Rd, [Rn, #imm5]
        memWr8(cpu.r[(insn >> 3) & 7u] + ((insn >> 6) & 31u), (uint8_t)cpu.r[insn & 7u]); return;
    }
    case 0x0F: { // LDRB Rd, [Rn, #imm5]
        cpu.r[insn & 7u] = memRd8(cpu.r[(insn >> 3) & 7u] + ((insn >> 6) & 31u)); return;
    }
    case 0x10: { // STRH Rd, [Rn, #imm5*2]
        memWr16(cpu.r[(insn >> 3) & 7u] + (((insn >> 6) & 31u) << 1), (uint16_t)cpu.r[insn & 7u]); return;
    }
    case 0x11: { // LDRH Rd, [Rn, #imm5*2]
        cpu.r[insn & 7u] = memRd16(cpu.r[(insn >> 3) & 7u] + (((insn >> 6) & 31u) << 1)); return;
    }
    case 0x12: { // STR Rd, [SP, #imm8*4]
        memWr32(cpu.r[13] + ((insn & 0xffu) << 2), cpu.r[(insn >> 8) & 7u]); return;
    }
    case 0x13: { // LDR Rd, [SP, #imm8*4]
        cpu.r[(insn >> 8) & 7u] = memRd32(cpu.r[13] + ((insn & 0xffu) << 2)); return;
    }
    case 0x14: { // ADD Rd, PC, #imm8*4
        cpu.r[(insn >> 8) & 7u] = ((pc + 4u) & ~3u) + ((insn & 0xffu) << 2); return;
    }
    case 0x15: { // ADD Rd, SP, #imm8*4
        cpu.r[(insn >> 8) & 7u] = cpu.r[13] + ((insn & 0xffu) << 2); return;
    }
    case 0x16: case 0x17: { // Misc 16-bit: ADD/SUB SP, SXTH/SXTB/UXTH/UXTB, PUSH, POP, REV, NOP
        uint32_t sub = (insn >> 8) & 15u;
        if (sub == 0u) { // ADD/SUB SP, #imm7*4
            uint32_t off = (insn & 0x7fu) << 2;
            cpu.r[13] = (insn & 0x80u) ? (cpu.r[13] - off) : (cpu.r[13] + off);
            return;
        }
        if (sub == 2u) { // SXTH, SXTB, UXTH, UXTB
            uint32_t rd = insn & 7u, rm = (insn >> 3) & 7u;
            switch ((insn >> 6) & 3u) {
            case 0: cpu.r[rd] = (uint32_t)(int32_t)(int16_t)cpu.r[rm]; break;
            case 1: cpu.r[rd] = (uint32_t)(int32_t)(int8_t)cpu.r[rm]; break;
            case 2: cpu.r[rd] = cpu.r[rm] & 0xffffu; break;
            case 3: cpu.r[rd] = cpu.r[rm] & 0xffu; break;
            }
            return;
        }
        if (sub == 4u || sub == 5u) { // PUSH
            uint32_t list = (insn & 0xffu) | ((sub & 1u) ? (1u << 14) : 0u);
            uint32_t sp = cpu.r[13] - (uint32_t)__builtin_popcount(list) * 4u;
            cpu.r[13] = sp;
            for (uint32_t i = 0; i < 15u; i++) {
                if (list & (1u << i)) { memWr32(sp, cpu.r[i]); sp += 4u; }
            }
            return;
        }
        if (sub == 0xAu) { // REV, REV16, REVSH
            uint32_t rd = insn & 7u, rm = (insn >> 3) & 7u;
            uint32_t v = cpu.r[rm];
            switch ((insn >> 6) & 3u) {
            case 0: cpu.r[rd] = __builtin_bswap32(v); break;
            case 1: cpu.r[rd] = ((v & 0x00ff00ffu) << 8) | ((v & 0xff00ff00u) >> 8); break;
            case 3: { uint16_t s = (uint16_t)(((v & 0xffu) << 8) | ((v >> 8) & 0xffu)); cpu.r[rd] = (uint32_t)(int32_t)(int16_t)s; break; }
            default: break;
            }
            return;
        }
        if (sub == 0xCu || sub == 0xDu) { // POP
            uint32_t list = insn & 0xffu;
            uint32_t sp = cpu.r[13];
            for (uint32_t i = 0; i < 8u; i++) {
                if (list & (1u << i)) { cpu.r[i] = memRd32(sp); sp += 4u; }
            }
            if (sub & 1u) {
                uint32_t target = memRd32(sp); sp += 4u;
                cpu.r[13] = sp;
                branchInterwork(cpu, target);
            } else {
                cpu.r[13] = sp;
            }
            return;
        }
        if (sub == 0xFu) return; // NOP / hints
        fprintf(stderr, "arm_interp: unhandled Thumb misc insn 0x%04x at pc=0x%x (lib+0x%x)\n", insn, pc, pc - LIB_BASE);
        exit(2);
    }
    case 0x18: { // STMIA Rn!, {list}
        uint32_t rn = (insn >> 8) & 7u, list = insn & 0xffu;
        uint32_t addr = cpu.r[rn];
        for (uint32_t i = 0; i < 8u; i++) {
            if (list & (1u << i)) { memWr32(addr, cpu.r[i]); addr += 4u; }
        }
        cpu.r[rn] = addr;
        return;
    }
    case 0x19: { // LDMIA Rn!, {list}
        uint32_t rn = (insn >> 8) & 7u, list = insn & 0xffu;
        uint32_t addr = cpu.r[rn];
        for (uint32_t i = 0; i < 8u; i++) {
            if (list & (1u << i)) { cpu.r[i] = memRd32(addr); addr += 4u; }
        }
        if (!(list & (1u << rn))) cpu.r[rn] = addr;
        return;
    }
    case 0x1A: case 0x1B: { // Conditional branch & SWI
        uint32_t cond = (insn >> 8) & 15u;
        if (cond == 0xFu) { // SWI / SVC
            onSvc(insn & 0xffu);
            return;
        }
        if (cond != 0xEu && condPass(cond, cpu.cpsr)) {
            cpu.r[15] = (uint32_t)((int32_t)(pc + 4u) + sext(insn & 0xffu, 8) * 2);
        }
        return;
    }
    case 0x1C: { // Unconditional branch B
        cpu.r[15] = (uint32_t)((int32_t)(pc + 4u) + sext(insn & 0x7ffu, 11) * 2);
        return;
    }
    case 0x1E: { // Long branch prefix (H=10): LR = PC + 4 + (sext11 << 12)
        cpu.r[14] = (uint32_t)((int32_t)(pc + 4u) + (sext(insn & 0x7ffu, 11) << 12));
        return;
    }
    case 0x1F: { // Long branch BL suffix (H=11)
        uint32_t target = cpu.r[14] + ((insn & 0x7ffu) << 1);
        cpu.r[14] = (pc + 2u) | 1u;
        cpu.r[15] = target & ~1u;
        return;
    }
    case 0x1D: { // Long branch BLX suffix (H=01, ARMv5TE)
        uint32_t target = (cpu.r[14] + ((insn & 0x7ffu) << 1)) & ~3u;
        cpu.r[14] = (pc + 2u) | 1u;
        cpu.cpsr &= ~FLAG_T;
        cpu.r[15] = target;
        return;
    }
    }
    fprintf(stderr, "arm_interp: unhandled Thumb insn 0x%04x at pc=0x%x (lib+0x%x)\n", insn, pc, pc - LIB_BASE);
    exit(2);
}

static void run(Cpu& cpu) {
    cpu.halted = false;
    uint8_t* const* const pt = g_pt->data();
    while (!cpu.halted) {
        uint32_t pc = cpu.r[15];
        uint8_t* page = pt[pc >> 12];
        if (__builtin_expect(!page, 0)) badAccess("fetch", pc, 4);
        if (cpu.cpsr & FLAG_T) {
            uint16_t insn;
            memcpy(&insn, page + (pc & 0xfffu), 2);
            execThumb(cpu, pc, insn);
        } else {
            uint32_t insn;
            memcpy(&insn, page + (pc & 0xfffu), 4);
            execArm(cpu, pc, insn);
        }
    }
}

} // namespace arm_interp
