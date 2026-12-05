// x86_64 instruction decoder, the Intel counterpart of a64.h.
//
// arm64 code can be read one word at a time from anywhere. Intel instructions vary in
// length, so a scan has to start at a function entry and step by decoded length. This
// decodes only what the probes read: length, opcode, operands' registers, displacement,
// immediate and branch target.
#ifndef NOTPROTON_UTIL_X64_H
#define NOTPROTON_UTIL_X64_H

#include <stdint.h>
#include <string.h>

enum {
    X64_RAX, X64_RCX, X64_RDX, X64_RBX, X64_RSP, X64_RBP, X64_RSI, X64_RDI,
    X64_R8, X64_R9, X64_R10, X64_R11, X64_R12, X64_R13, X64_R14, X64_R15,
    X64_RIP  = 16,
    X64_NONE = 255,
};

typedef struct {
    uint8_t   len;
    uint8_t   map;      // 0 one-byte, 1 0F, 2 0F38, 3 0F3A
    uint8_t   op;
    uint8_t   wide;     // REX.W
    uint8_t   opsize;   // 66 prefix
    uint8_t   has_modrm;
    uint8_t   vex;
    uint8_t   mod;
    uint8_t   ext;      // ModRM.reg without REX.R, the opcode extension of group opcodes
    uint8_t   reg;      // ModRM.reg with REX.R
    uint8_t   rm;       // register operand when mod == 3
    uint8_t   base;     // memory operand base, X64_RIP or X64_NONE
    uint8_t   index;    // X64_NONE when absent
    uint8_t   scale;    // log2
    uint8_t   disp_off; // where the displacement sits in the instruction, 0 without one
    int32_t   disp;
    int64_t   imm;
    uintptr_t target;   // rel8/rel32 branch target, or the address of a RIP operand
} x64_insn_t;

static inline int x64__has_modrm(int map, uint8_t op) {
    if (map == 0) {
        if (op < 0x40) return (op & 7) < 4;
        if (op == 0x62 || op == 0x63 || op == 0x69 || op == 0x6B) return 1;
        if (op >= 0x80 && op <= 0x8F) return 1;
        if (op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0xC7) return 1;
        if (op >= 0xD0 && op <= 0xD3) return 1;
        if (op >= 0xD8 && op <= 0xDF) return 1;
        return op == 0xF6 || op == 0xF7 || op == 0xFE || op == 0xFF;
    }
    if (map == 1) {
        if (op >= 0x80 && op <= 0x8F) return 0;
        if (op >= 0xC8 && op <= 0xCF) return 0;
        if (op >= 0x30 && op <= 0x37) return 0;
        switch (op) {
            case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0B: case 0x0E:
            case 0x77: case 0xA0: case 0xA1: case 0xA2: case 0xA8: case 0xA9: case 0xAA:
                return 0;
        }
        return 1;
    }
    return 1;
}

// Decodes the instruction at `pc`. 0 when it is not one this knows.
static inline int x64_decode(uintptr_t pc, x64_insn_t *out) {
    const uint8_t *s = (const uint8_t *)pc, *p = s;
    memset(out, 0, sizeof(*out));
    out->rm = out->reg = out->base = out->index = X64_NONE;

    for (;; p++) {
        if (p - s > 14) return 0;
        if (*p == 0x66) { out->opsize = 1; continue; }
        if (*p == 0xF0 || *p == 0xF2 || *p == 0xF3 || *p == 0x2E || *p == 0x36 ||
            *p == 0x3E || *p == 0x26 || *p == 0x64 || *p == 0x65 || *p == 0x67)
            continue;
        break;
    }

    uint8_t r = 0, x = 0, b = 0;
    int evex = 0;
    if ((*p & 0xF0) == 0x40) {
        out->wide = (*p >> 3) & 1;
        r = (*p >> 2) & 1; x = (*p >> 1) & 1; b = *p & 1;
        p++;
    }
    if (*p == 0xC5) {
        out->vex = 1; out->map = 1;
        r = !(p[1] >> 7);
        p += 2;
    } else if (*p == 0xC4) {
        out->vex = 1;
        r = !(p[1] >> 7); x = !((p[1] >> 6) & 1); b = !((p[1] >> 5) & 1);
        out->map = p[1] & 0x1F;
        out->wide = p[2] >> 7;
        if (out->map < 1 || out->map > 3) return 0;
        p += 3;
    } else if (*p == 0x62) {
        evex = out->vex = 1;
        r = !(p[1] >> 7); x = !((p[1] >> 6) & 1); b = !((p[1] >> 5) & 1);
        out->map = p[1] & 7;
        out->wide = p[2] >> 7;
        if (out->map < 1 || out->map > 3) return 0;
        p += 4;
    } else if (*p == 0x0F) {
        p++;
        out->map = 1;
        if (*p == 0x38)      { out->map = 2; p++; }
        else if (*p == 0x3A) { out->map = 3; p++; }
    }
    uint8_t op = out->op = *p++;

    if (out->map == 0) {        // not encodable in 64-bit mode
        switch (op) {
            case 0x06: case 0x07: case 0x0E: case 0x16: case 0x17: case 0x1E: case 0x1F:
            case 0x27: case 0x2F: case 0x37: case 0x3F: case 0x60: case 0x61: case 0x82:
            case 0x9A: case 0xCE: case 0xD4: case 0xD5: case 0xD6: case 0xEA:
                return 0;
        }
    }

    out->has_modrm = (uint8_t)((out->vex && !(out->map == 1 && op == 0x77)) ||
                               (!out->vex && x64__has_modrm(out->map, op)));
    if (out->has_modrm) {
        uint8_t m = *p++;
        out->mod = m >> 6;
        out->ext = (m >> 3) & 7;
        out->reg = (uint8_t)(out->ext | (r << 3));
        uint8_t low = m & 7;
        if (out->mod == 3) {
            out->rm = (uint8_t)(low | (b << 3));
        } else {
            int dlen = out->mod == 1 ? 1 : out->mod == 2 ? 4 : 0;
            if (low == 4) {
                uint8_t sib = *p++;
                uint8_t idx = (uint8_t)(((sib >> 3) & 7) | (x << 3));
                out->scale = sib >> 6;
                if (idx != 4) out->index = idx;
                if ((sib & 7) == 5 && out->mod == 0) dlen = 4;
                else out->base = (uint8_t)((sib & 7) | (b << 3));
            } else if (low == 5 && out->mod == 0) {
                out->base = X64_RIP;
                dlen = 4;
            } else {
                out->base = (uint8_t)(low | (b << 3));
            }
            if (dlen) out->disp_off = (uint8_t)(p - s);
            if (dlen == 1) out->disp = (int8_t)*p;
            else if (dlen == 4) memcpy(&out->disp, p, 4);
            p += dlen;
        }
    }

    int ilen = 0, rel = 0;
    if (evex || out->vex) {
        if (out->map == 3) ilen = 1;
        else if (out->map == 1 && ((op >= 0x70 && op <= 0x73) || op == 0xC2 || op == 0xC4 ||
                                   op == 0xC5 || op == 0xC6)) ilen = 1;
    } else if (out->map == 0) {
        int z = out->opsize ? 2 : 4;
        if (op < 0x40 && (op & 7) == 4) ilen = 1;
        else if (op < 0x40 && (op & 7) == 5) ilen = z;
        else if (op >= 0x70 && op <= 0x7F) { ilen = 1; rel = 1; }
        else if (op >= 0xB0 && op <= 0xB7) ilen = 1;
        else if (op >= 0xB8 && op <= 0xBF) ilen = out->wide ? 8 : z;
        else if (op >= 0xA0 && op <= 0xA3) ilen = 8;
        else if (op >= 0xE0 && op <= 0xE3) { ilen = 1; rel = 1; }
        else switch (op) {
            case 0x68: case 0x69: case 0x81: case 0xC7: case 0xA9: ilen = z; break;
            case 0x6A: case 0x6B: case 0x80: case 0x83: case 0xC0: case 0xC1: case 0xC6:
            case 0xA8: case 0xCD: case 0xE4: case 0xE5: case 0xE6: case 0xE7: ilen = 1; break;
            case 0xC2: case 0xCA: ilen = 2; break;
            case 0xC8: ilen = 3; break;
            case 0xE8: case 0xE9: ilen = 4; rel = 1; break;
            case 0xEB: ilen = 1; rel = 1; break;
            case 0xF6: ilen = out->ext < 2 ? 1 : 0; break;
            case 0xF7: ilen = out->ext < 2 ? z : 0; break;
        }
    } else if (out->map == 1) {
        if (op >= 0x80 && op <= 0x8F) { ilen = 4; rel = 1; }
        else if ((op >= 0x70 && op <= 0x73) || op == 0xA4 || op == 0xAC || op == 0xBA ||
                 op == 0xC2 || op == 0xC4 || op == 0xC5 || op == 0xC6) ilen = 1;
    } else if (out->map == 3) {
        ilen = 1;
    }

    if (ilen == 1) out->imm = (int8_t)*p;
    else if (ilen == 2) { int16_t v; memcpy(&v, p, 2); out->imm = v; }
    else if (ilen == 4) { int32_t v; memcpy(&v, p, 4); out->imm = v; }
    else if (ilen == 8) memcpy(&out->imm, p, 8);
    p += ilen;

    if (p - s > 15) return 0;
    out->len = (uint8_t)(p - s);
    if (rel) out->target = pc + out->len + (uintptr_t)(intptr_t)out->imm;
    else if (out->base == X64_RIP) out->target = pc + out->len + (uintptr_t)(intptr_t)out->disp;
    return 1;
}

static inline int x64_is_call(const x64_insn_t *i) { return !i->map && i->op == 0xE8; }

static inline int x64_is_indirect_call(const x64_insn_t *i) {
    return !i->map && i->op == 0xFF && (i->ext == 2 || i->ext == 3);
}

static inline int x64_is_any_call(const x64_insn_t *i) {
    return x64_is_call(i) || x64_is_indirect_call(i);
}

static inline int x64_is_jmp(const x64_insn_t *i) {
    return !i->map && (i->op == 0xE9 || i->op == 0xEB);
}

static inline int x64_is_jcc(const x64_insn_t *i) {
    return (i->map == 0 && i->op >= 0x70 && i->op <= 0x7F) ||
           (i->map == 1 && !i->vex && i->op >= 0x80 && i->op <= 0x8F);
}

// The condition nibble of a Jcc. 4 is JE/JZ, 5 is JNE/JNZ.
static inline int x64_cc(const x64_insn_t *i) { return i->op & 0xF; }

static inline int x64_is_ret(const x64_insn_t *i) {
    return !i->map && (i->op == 0xC3 || i->op == 0xC2);
}

static inline int x64_is_indirect_jmp(const x64_insn_t *i) {
    return !i->map && i->op == 0xFF && (i->ext == 4 || i->ext == 5);
}

// LEA r64, [RIP+disp]. `target` is the address.
static inline int x64_is_lea_rip(const x64_insn_t *i) {
    return !i->map && i->op == 0x8D && i->wide && i->base == X64_RIP;
}

// MOV r64, [RIP+disp]. `target` is the slot.
static inline int x64_is_load_rip(const x64_insn_t *i) {
    return !i->map && i->op == 0x8B && i->wide && i->base == X64_RIP;
}

// MOV r, [base+disp] with no index.
static inline int x64_is_load(const x64_insn_t *i, int wide) {
    return !i->map && i->op == 0x8B && i->mod != 3 && i->wide == wide && !i->opsize &&
           i->base < 16 && i->index == X64_NONE;
}

// MOV r64, r64. Writes source and destination.
static inline int x64_mov_rr(const x64_insn_t *i, uint8_t *dst, uint8_t *src) {
    if (i->map || i->mod != 3 || !i->wide) return 0;
    if (i->op == 0x89) { *dst = i->rm;  *src = i->reg; return 1; }
    if (i->op == 0x8B) { *dst = i->reg; *src = i->rm;  return 1; }
    return 0;
}

#endif // NOTPROTON_UTIL_X64_H
