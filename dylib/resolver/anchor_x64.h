// The instruction-reading half of anchor.c for Intel. Included by anchor.c only.
//
// References and calls are found by looking for their encoding at every byte, then
// confirmed by decoding the containing function from its entry. Signature databases for
// this architecture give insn_pair_in_fn words as the first four bytes of each
// instruction, little-endian.
#include "../util/x64.h"

static uintptr_t containing_fn(const struct mach_header_64 *mh, intptr_t slide,
                               uintptr_t text, size_t text_sz, uintptr_t pc) {
    uintptr_t code, start, end;
    size_t code_sz;
    if (np_find_section(mh, slide, "__TEXT", "__text", &code, &code_sz) != 0 ||
        code < text || code - text > text_sz || code_sz > text_sz - (code - text))
        return 0;
    if (np_function_bounds(mh, slide, pc, &start, &end) != 0) return 0;
    return start < code || end > code + code_sz ? 0 : start;
}

// Whether `pc` starts an instruction, and which.
static int insn_in_fn(const struct mach_header_64 *mh, intptr_t slide, uintptr_t pc,
                      x64_insn_t *out) {
    uintptr_t start, end;
    if (np_function_bounds(mh, slide, pc, &start, &end) != 0) return 0;
    for (uintptr_t at = start; at <= pc && x64_decode(at, out); at += out->len)
        if (at == pc) return 1;
    return 0;
}

static int32_t disp_at(uintptr_t p) {
    int32_t d;
    memcpy(&d, (const void *)p, 4);
    return d;
}

static uintptr_t xref_to_va(const struct mach_header_64 *mh, intptr_t slide,
                            uintptr_t text, size_t text_sz, uintptr_t target,
                            int nth, int indirect) {
    if (text_sz < 7) return 0;
    uint8_t op = indirect ? 0x8B : 0x8D;
    uintptr_t first = 0;
    int seen = 0;

    for (uintptr_t pc = text; pc <= text + text_sz - 7; pc++) {
        const uint8_t *b = (const uint8_t *)pc;
        if (b[1] != op || (b[0] & 0xFB) != 0x48 || (b[2] & 0xC7) != 0x05) continue;
        if (pc + 7 + (uintptr_t)(intptr_t)disp_at(pc + 3) != target) continue;
        x64_insn_t i;
        if (!insn_in_fn(mh, slide, pc, &i)) continue;

        seen++;
        if (nth > 0) {
            if (seen == nth) return pc;
            continue;
        }
        if (first) return 0;            // ambiguous and no ordinal given
        first = pc;
    }
    return nth > 0 ? 0 : first;
}

// Follow the single branch that targets `callee`
static uintptr_t sole_caller(const struct mach_header_64 *mh, intptr_t slide,
                             uintptr_t text, size_t text_sz, uintptr_t callee,
                             int tail) {
    if (text_sz < 5) return 0;
    uintptr_t home = tail ? containing_fn(mh, slide, text, text_sz, callee) : 0;
    if (!home) home = callee;
    uintptr_t found = 0;

    for (uintptr_t pc = text; pc <= text + text_sz - 5; pc++) {
        uint8_t op = *(const uint8_t *)pc;
        uintptr_t t;
        if (op == (tail ? 0xE9 : 0xE8))
            t = pc + 5 + (uintptr_t)(intptr_t)disp_at(pc + 1);
        else if (tail && op == 0xEB)
            t = pc + 2 + (uintptr_t)(intptr_t)*(const int8_t *)(pc + 1);
        else
            continue;
        if (t != callee) continue;
        x64_insn_t i;
        if (!insn_in_fn(mh, slide, pc, &i)) continue;
        if (tail && containing_fn(mh, slide, text, text_sz, pc) == home) continue;
        if (found) return 0;            // more than one caller
        found = pc;
    }
    return found ? containing_fn(mh, slide, text, text_sz, found) : 0;
}

static uintptr_t scan_for_insn(uintptr_t text, size_t text_sz, uintptr_t start,
                               uint32_t opcode, uint32_t opmask, int nth) {
    (void)text; (void)text_sz; (void)start; (void)opcode; (void)opmask; (void)nth;
    NP_WARN("anchor: insn_after_string is not supported on x86_64");
    return 0;
}

static uintptr_t body_end(const struct mach_header_64 *mh, intptr_t slide,
                          uintptr_t fn, uintptr_t text, size_t text_sz) {
    uintptr_t start, end;
    if (np_function_bounds(mh, slide, fn, &start, &end) != 0 ||
        start != fn || end <= fn || end > text + text_sz)
        return fn;
    return end;
}

static uintptr_t nth_call_target(const struct mach_header_64 *mh, intptr_t slide,
                                 uintptr_t fn, uintptr_t text, size_t text_sz,
                                 int nth) {
    uintptr_t end = body_end(mh, slide, fn, text, text_sz);
    int seen = 0;
    x64_insn_t i;
    for (uintptr_t pc = fn; pc < end && x64_decode(pc, &i); pc += i.len) {
        if (!x64_is_call(&i) || ++seen != nth) continue;
        uintptr_t t = i.target;
        if (t < text || t >= text + text_sz) return 0;
        x64_insn_t through;
        if (x64_decode(t, &through) && x64_is_jmp(&through) &&
            through.target >= text && through.target < text + text_sz)
            t = through.target;
        return t;
    }
    return 0;
}

static uintptr_t sole_insn_pair(const struct mach_header_64 *mh, intptr_t slide,
                                uintptr_t fn, uintptr_t text, size_t text_sz,
                                const np_insn_pair_t *p) {
    if (p->tie_mask) {
        NP_WARN("anchor: tie_mask has no meaning on x86_64");
        return 0;
    }
    uintptr_t end = body_end(mh, slide, fn, text, text_sz), found = 0;
    x64_insn_t i;
    for (uintptr_t pc = fn; pc < end && x64_decode(pc, &i); pc += i.len) {
        uintptr_t next = pc + i.len;
        if (next + 4 > end) break;
        uint32_t a, b;
        memcpy(&a, (const void *)pc, 4);
        memcpy(&b, (const void *)next, 4);
        if ((a & p->first_mask) != p->first || (b & p->second_mask) != p->second) continue;
        if (found) return 0;
        found = p->land_on_second ? next : pc;
    }
    return found;
}

static int find_selrefs(const struct mach_header_64 *mh, intptr_t slide,
                        uintptr_t *out_base, size_t *out_size) {
    for (int s = 0; s < N_DATA_SEGS; s++) {
        if (np_find_section(mh, slide, data_segs[s], "__objc_selrefs",
                            out_base, out_size) == 0)
            return 0;
    }
    return -1;
}

// Intel builds have no selector stubs. A message send loads the selector from its slot
// and calls objc_msgSend through a pointer, so the load stands for the call.
static int body_matches_calls(const struct mach_header_64 *mh, intptr_t slide,
                              uintptr_t fn, uintptr_t end,
                              uintptr_t selrefs, size_t selrefs_sz,
                              const np_anchor_t *anchor) {
    int wanted = 0;
    x64_insn_t i;
    for (uintptr_t pc = fn; pc < end; pc += i.len) {
        if (!x64_decode(pc, &i)) return 0;
        if (anchor->no_data_refs && i.base == X64_RIP) return 0;
        if (anchor->calls_exact && x64_is_indirect_call(&i)) return 0;

        const char *want = wanted < anchor->call_count ? anchor->calls[wanted] : NULL;
        if (x64_is_load_rip(&i) && selrefs_sz >= sizeof(uintptr_t) &&
            i.target >= selrefs && i.target - selrefs <= selrefs_sz - sizeof(uintptr_t)) {
            const char *sel = *(const char *const *)i.target;
            if (want && want[0] == NP_SELECTOR_MARK && sel && strcmp(sel, want + 1) == 0)
                wanted++;
            continue;
        }
        if (!x64_is_call(&i)) continue;
        const char *sym = np_import_stub_symbol(mh, slide, i.target);
        if (want && want[0] != NP_SELECTOR_MARK && sym && strcmp(sym, want) == 0) {
            wanted++;
            continue;
        }
        if (anchor->calls_exact) return 0;
    }
    return wanted == anchor->call_count;
}

static uintptr_t sole_fn_by_calls(const struct mach_header_64 *mh, intptr_t slide,
                                  uintptr_t text, size_t text_sz,
                                  const np_anchor_t *anchor) {
    if (anchor->call_count < 1) return 0;
    const char *first = anchor->calls[0];
    int by_selector = first[0] == NP_SELECTOR_MARK;

    uintptr_t selrefs = 0, seed = 0;
    size_t selrefs_sz = 0;
    find_selrefs(mh, slide, &selrefs, &selrefs_sz);
    if (by_selector) {
        for (size_t o = 0; o + sizeof(uintptr_t) <= selrefs_sz; o += sizeof(uintptr_t)) {
            const char *sel = *(const char *const *)(selrefs + o);
            if (sel && strcmp(sel, first + 1) == 0) { seed = selrefs + o; break; }
        }
    } else {
        seed = np_import_stub_for_symbol(mh, slide, first);
    }
    if (!seed) {
        NP_WARN("anchor: nothing calls '%s'", first);
        return 0;
    }

    uintptr_t code;
    size_t code_sz;
    if (np_find_section(mh, slide, "__TEXT", "__text", &code, &code_sz) != 0 ||
        code < text || code - text > text_sz || code_sz > text_sz - (code - text) ||
        code_sz < 7) {
        NP_WARN("anchor: no usable __text for '%s'", first);
        return 0;
    }

    uintptr_t found = 0, prev_end = 0;
    for (uintptr_t pc = code; pc <= code + code_sz - 7; pc++) {
        if (pc < prev_end) continue;
        const uint8_t *b = (const uint8_t *)pc;
        if (by_selector) {
            if (b[1] != 0x8B || (b[0] & 0xFB) != 0x48 || (b[2] & 0xC7) != 0x05 ||
                pc + 7 + (uintptr_t)(intptr_t)disp_at(pc + 3) != seed) continue;
        } else if (b[0] != 0xE8 || pc + 5 + (uintptr_t)(intptr_t)disp_at(pc + 1) != seed) {
            continue;
        }

        // A caller without bounds could hide a second match.
        uintptr_t fn, end;
        if (np_function_bounds(mh, slide, pc, &fn, &end) != 0 ||
            fn < code || end > code + code_sz) {
            NP_WARN("anchor: '%s' caller at 0x%lx has no usable function bounds",
                    first, (unsigned long)(pc - (uintptr_t)slide));
            return 0;
        }
        prev_end = end;

        if (!body_matches_calls(mh, slide, fn, end, selrefs, selrefs_sz, anchor)) continue;
        if (found) {
            NP_WARN("anchor: '%s' call shape matches 0x%lx and 0x%lx", first,
                    (unsigned long)(found - (uintptr_t)slide),
                    (unsigned long)(fn - (uintptr_t)slide));
            return 0;
        }
        found = fn;
    }
    return found;
}
