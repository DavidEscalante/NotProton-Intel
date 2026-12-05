// The instruction-reading half of compat.c for Intel. Included by compat.c only.
#include "../util/x64.h"

#define X64_CALLER_SAVED ((1u << X64_RAX) | (1u << X64_RCX) | (1u << X64_RDX) | \
                          (1u << X64_RSI) | (1u << X64_RDI) | (1u << X64_R8) |  \
                          (1u << X64_R9)  | (1u << X64_R10) | (1u << X64_R11))

// Follows which registers still hold an argument, given the ones that did before `i`.
static uint32_t still_holds(uint32_t holds, const x64_insn_t *i) {
    uint8_t dst, src;
    if (x64_mov_rr(i, &dst, &src))
        return (holds & ~(1u << dst)) | ((holds >> src & 1u) << dst);
    if (x64_is_any_call(i)) return holds & ~X64_CALLER_SAVED;
    if (!i->map && (i->op == 0x8B || i->op == 0x8D || i->op == 0x33)) return holds & ~(1u << i->reg);
    if (!i->map && i->op == 0x31 && i->mod == 3) return holds & ~(1u << i->rm);
    return holds;
}

int np_compat_probe_tool_layout(uintptr_t appid_gate, uintptr_t oslist_gate) {
    (void)oslist_gate;
    if (!appid_gate) return 0;

    x64_insn_t load, test, branch, i;
    if (!x64_decode(appid_gate, &load) || !x64_is_load(&load, 0) || load.base != X64_RAX) {
        NP_WARN("np_compat_probe_tool_layout: 0x%lx is not the appid load",
                (unsigned long)appid_gate);
        return 0;
    }
    uintptr_t pc = appid_gate + load.len;
    if (!x64_decode(pc, &test) || test.map || test.op != 0x85 || test.mod != 3 || test.wide ||
        test.reg != load.reg || test.rm != load.reg ||
        !x64_decode(pc + test.len, &branch) || !x64_is_jcc(&branch) || x64_cc(&branch) != 4) {
        NP_WARN("np_compat_probe_tool_layout: no appid branch after 0x%lx",
                (unsigned long)appid_gate);
        return 0;
    }

    // The install field is the first thing the local path wants, within a few
    // instructions of the branch landing.
    int32_t install_off = 0;
    pc = branch.target;
    for (int n = 0; n < 8 && x64_decode(pc, &i); n++, pc += i.len) {
        if (x64_is_load(&i, 1) && i.base == X64_RAX) { install_off = i.disp; break; }
        if (x64_is_any_call(&i)) break;
    }
    if (!install_off) {
        NP_WARN("np_compat_probe_tool_layout: no install load at 0x%lx",
                (unsigned long)branch.target);
        return 0;
    }

    int32_t by_appid   = load.disp   - COMPAT_TOOL_APPID_OFF;
    int32_t by_install = install_off - COMPAT_TOOL_INSTALL_OFF;
    if (by_appid < 0 || by_appid != by_install) {
        NP_ERR("np_compat_probe_tool_layout: appid moved %+d and install moved %+d; "
               "the tool layout no longer shifts as one block", by_appid, by_install);
        return 0;
    }

    g_tool_shift = by_appid;
    if (g_tool_shift)
        NP_LOG("np_compat_probe_tool_layout: tool fields from install onward are "
               "%+d from the baseline (appid 0x%x, install 0x%x)",
               g_tool_shift, (unsigned)load.disp, (unsigned)install_off);
    return 1;
}

static uint32_t g_enabled_off = COMPAT_MANAGER_ENABLED_OFF;

int np_compat_probe_enabled_off(uintptr_t bis_enabled) {
    if (!bis_enabled) return 0;

    uint32_t holds = 1u << X64_RDI;
    uintptr_t pc = bis_enabled;
    x64_insn_t i;
    for (; pc < bis_enabled + 0x80 && x64_decode(pc, &i); pc += i.len) {
        // The flag is the first byte of the manager the body tests.
        int reads_byte = i.index == X64_NONE && i.mod != 3 && i.has_modrm &&
                         ((!i.map && i.op == 0x80 && i.ext == 7) ||   // CMP m8, imm8
                          (!i.map && (i.op == 0x8A || i.op == 0x38 || i.op == 0x3A)) ||
                          (i.map == 1 && !i.vex && i.op == 0xB6));    // MOVZX r32, m8
        if (!reads_byte || i.base >= 16 || !(holds >> i.base & 1u)) {
            holds = still_holds(holds, &i);
            continue;
        }
        if (i.disp < 0x100) {
            NP_ERR("np_compat_probe_enabled_off: 0x%x is too low to be the enabled "
                   "flag; refusing to write it", (unsigned)i.disp);
            return 0;
        }
        if ((uint32_t)i.disp != g_enabled_off)
            NP_LOG("np_compat_probe_enabled_off: enabled flag at 0x%x, %+d from the "
                   "baseline", (unsigned)i.disp, i.disp - COMPAT_MANAGER_ENABLED_OFF);
        g_enabled_off = (uint32_t)i.disp;
        return 1;
    }
    NP_WARN("np_compat_probe_enabled_off: no flag read at 0x%lx", (unsigned long)bis_enabled);
    return 0;
}

static uint32_t g_windows_only_off;

int np_compat_probe_windows_only_off(uintptr_t get_wildcard_mapping, uintptr_t lookup) {
    if (!get_wildcard_mapping || !lookup) return 0;

    // Right before calling the lookup, GetWildcardMapping puts manager + offset in rdi.
    int32_t off = 0;
    x64_insn_t i;
    uintptr_t pc = get_wildcard_mapping;
    for (; pc < get_wildcard_mapping + 0x100 && x64_decode(pc, &i); pc += i.len) {
        if (x64_is_call(&i) && i.target == lookup) {
            if (off <= 0) break;
            g_windows_only_off = (uint32_t)off;
            NP_LOG("np_compat_probe_windows_only_off: windows-only table at 0x%x",
                   g_windows_only_off);
            return 1;
        }
        if (x64_is_any_call(&i))
            off = 0;
        else if (!i.map && i.op == 0x8D && i.wide && i.reg == X64_RDI)
            off = i.base < 16 && i.base != X64_RSP && i.base != X64_RBP &&
                  i.index == X64_NONE ? i.disp : 0;
        else if (!i.map && (i.op == 0x81 || i.op == 0x83) && i.ext == 0 && i.wide &&
                 i.mod == 3 && i.rm == X64_RDI)
            off = (int32_t)i.imm;
    }
    NP_WARN("np_compat_probe_windows_only_off: no table argument for 0x%lx in 0x%lx",
            (unsigned long)lookup, (unsigned long)get_wildcard_mapping);
    return 0;
}

int np_compat_probe_head_shift(uintptr_t yld_register_tool) {
    if (!yld_register_tool) return 0;

    uint32_t holds = 1u << X64_RSI;
    uintptr_t pc = yld_register_tool;
    x64_insn_t i;
    for (int n = 0; n < 64 && x64_decode(pc, &i); n++, pc += i.len) {
        if (!x64_is_load(&i, 1) || !(holds >> i.base & 1u)) {
            holds = still_holds(holds, &i);
            continue;
        }
        int32_t shift = i.disp - COMPAT_TOOL_NAME_OFF;
        if (shift < 0 || shift % 8 || shift > g_tool_shift) {
            NP_ERR("np_compat_probe_head_shift: the name loads from +0x%x, which leaves the "
                   "head %+d against a tail of %+d", (unsigned)i.disp, shift, g_tool_shift);
            return 0;
        }
        g_head_shift = shift;
        if (shift)
            NP_LOG("np_compat_probe_head_shift: tool fields from +0x%x to install are %+d "
                   "from the baseline (name 0x%x)", COMPAT_TOOL_HEAD_OFF, shift,
                   (unsigned)i.disp);
        return 1;
    }
    NP_WARN("np_compat_probe_head_shift: no name load from the tool in 0x%lx",
            (unsigned long)yld_register_tool);
    return 0;
}

// Reads the byte at [RDI+flag] and returns it, with or without a frame. Code padding may
// not follow the getter, so this stops at the RET.
static int is_enabled_getter(uintptr_t fn) {
    int reads = 0;
    x64_insn_t i;
    uintptr_t pc = fn;
    for (int n = 0; n < 6 && x64_decode(pc, &i); n++, pc += i.len) {
        uint8_t dst, src;
        if (x64_is_ret(&i)) return reads;
        if (!i.map && (i.op == 0x55 || i.op == 0x5D)) continue;       // PUSH/POP RBP
        if (x64_mov_rr(&i, &dst, &src) && dst == X64_RBP && src == X64_RSP) continue;
        int byte_load = (!i.map && i.op == 0x8A) || (i.map == 1 && !i.vex && i.op == 0xB6);
        if (reads || !byte_load || i.mod == 3 || i.base != X64_RDI || i.index != X64_NONE ||
            i.reg != X64_RAX || i.disp != (int32_t)np_compat_enabled_off())
            return 0;
        reads = 1;
    }
    return 0;
}
