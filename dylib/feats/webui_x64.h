// The instruction-reading half of webui.c for Intel. Included by webui.c only.
#include "../util/x64.h"

static int in_text(uintptr_t va) {
    return g_text_base && va >= g_text_base && va < g_text_end;
}

static uintptr_t fn_end(uintptr_t fn) {
    uintptr_t start, end;
    if (!g_mh || np_function_bounds(g_mh, g_slide, fn, &start, &end) != 0 || start != fn)
        return fn;
    return end;
}

// The last call before `site` in its function, when it is within ACCESSOR_LOOKBACK.
static uintptr_t call_before(uintptr_t site) {
    uintptr_t start, end, last = 0;
    int since = 0;
    x64_insn_t i;
    if (np_function_bounds(g_mh, g_slide, site, &start, &end) != 0) return 0;
    for (uintptr_t pc = start; pc < site; pc += i.len) {
        if (!x64_decode(pc, &i)) return 0;
        since++;
        if (x64_is_call(&i)) { last = i.target; since = 0; }
    }
    return since < ACCESSOR_LOOKBACK ? last : 0;
}

static uintptr_t find_accessor(uintptr_t register_fn, uintptr_t text_base,
                               size_t text_size, int *out_sites) {
    uintptr_t end = text_base + text_size, winner = 0;
    int agree = 0, disagree = 0, silent = 0;

    for (uintptr_t pc = text_base; pc + 5 <= end; pc++) {
        if (*(const uint8_t *)pc != 0xE8) continue;
        int32_t rel;
        memcpy(&rel, (const void *)(pc + 1), 4);
        if (pc + 5 + (uintptr_t)(intptr_t)rel != register_fn) continue;

        uintptr_t accessor = call_before(pc);
        if (!accessor)                        silent++;
        else if (!winner)                     { winner = accessor; agree = 1; }
        else if (accessor == winner)          agree++;
        else                                  disagree++;
    }

    if (disagree || agree < MIN_SITES || !in_text(winner)) {
        NP_ERR("webui: %d registration sites reach the registry through 0x%lx, %d through "
               "something else and %d through nothing this reads", agree,
               (unsigned long)winner, disagree, silent);
        return 0;
    }
    if (out_sites) *out_sites = agree;
    return winner;
}

// The dispatcher tests the result of one call for zero and jumps when it is. That is the
// request-body parse.
static uintptr_t find_parse(uintptr_t dispatch_fn) {
    uintptr_t found = 0, end = fn_end(dispatch_fn);
    int hits = 0;
    x64_insn_t i, test, branch;

    for (uintptr_t pc = dispatch_fn; pc < end && x64_decode(pc, &i); pc += i.len) {
        if (!x64_is_call(&i) || !in_text(i.target)) continue;
        uintptr_t at = pc + i.len;
        if (!x64_decode(at, &test) || test.map || test.op != 0x84 || test.mod != 3 ||
            test.reg != X64_RAX || test.rm != X64_RAX) continue;             // TEST AL, AL
        if (!x64_decode(at + test.len, &branch) || !x64_is_jcc(&branch) ||
            x64_cc(&branch) != 4) continue;
        found = i.target;
        hits++;
    }

    if (hits != 1) {
        NP_ERR("webui: the dispatcher tests %d of its calls for failure, so none of them "
               "is certainly the parse", hits);
        return 0;
    }
    return found;
}

uintptr_t np_webui_lookup_site(uintptr_t register_fn, uintptr_t dispatch_fn) {
    if (!register_fn || !dispatch_fn) return 0;

    uintptr_t lookup = 0, site = 0, end = fn_end(register_fn);
    int hits = 0;
    x64_insn_t i;
    for (uintptr_t pc = register_fn; pc < end && x64_decode(pc, &i); pc += i.len)
        if (x64_is_call(&i)) { lookup = i.target; break; }

    end = fn_end(dispatch_fn);
    for (uintptr_t pc = dispatch_fn; lookup && pc < end && x64_decode(pc, &i); pc += i.len)
        if (x64_is_call(&i) && i.target == lookup) { site = pc; hits++; }

    if (hits != 1) {
        NP_ERR("webui: the dispatcher at 0x%lx reaches the route lookup 0x%lx %d "
               "times, where one call is the whole basis for trusting it",
               (unsigned long)dispatch_fn, (unsigned long)lookup, hits);
        return 0;
    }
    NP_DBG("webui: route lookup 0x%lx called from 0x%lx",
           (unsigned long)lookup, (unsigned long)site);
    return site;
}

static int fn_calls(uintptr_t fn, uintptr_t target) {
    uintptr_t end = fn_end(fn);
    x64_insn_t i;
    for (uintptr_t pc = fn; pc < end && x64_decode(pc, &i); pc += i.len)
        if (x64_is_call(&i) && i.target == target) return 1;
    return 0;
}

static int vtable_run(uintptr_t vptr);
static int handler_slot(uintptr_t vptr, int run);

// The job vtable a factory installs. The factory may inline the constructor or call it,
// so both it and what it calls are read.
static uintptr_t vtable_in(uintptr_t fn, int *slot_out, int *run_out) {
    uintptr_t end = fn_end(fn);
    x64_insn_t i;
    for (uintptr_t pc = fn; pc < end && x64_decode(pc, &i); pc += i.len) {
        if (!x64_is_lea_rip(&i) || (i.target & 7)) continue;
        if (i.target < g_const_base + 16 || i.target + 8 * VT_SLOTS >= g_const_end) continue;

        int run = vtable_run(i.target);
        if (run < VT_RUN_MIN) continue;
        int slot = handler_slot(i.target, run);
        if (slot < 0) continue;

        *slot_out = slot;
        *run_out  = run;
        return i.target;
    }
    return 0;
}

static uintptr_t vtable_from_factory(uintptr_t factory, int *slot_out, int *run_out) {
    uintptr_t vptr = vtable_in(factory, slot_out, run_out);
    uintptr_t end = fn_end(factory);
    x64_insn_t i;
    for (uintptr_t pc = factory; !vptr && pc < end && x64_decode(pc, &i); pc += i.len)
        if (x64_is_call(&i) && in_text(i.target))
            vptr = vtable_in(i.target, slot_out, run_out);
    if (!vptr)
        NP_DBG("webui: nothing in the job factory at 0x%lx reads as a job class built on "
               "a single base", (unsigned long)factory);
    return vptr;
}

static int notify_slot(uintptr_t vtable, uintptr_t task_name) {
    for (int slot = 0; slot < VT_SLOTS; slot++) {
        uintptr_t fn = *(const uintptr_t *)(vtable + 8 * (uintptr_t)slot);
        if (!in_text(fn)) continue;
        uintptr_t end = fn_end(fn);
        x64_insn_t i;
        for (uintptr_t pc = fn; pc < end && x64_decode(pc, &i); pc += i.len)
            if (x64_is_lea_rip(&i) && i.target == task_name) return slot;
    }
    return -1;
}
