// Inline hooks for Intel Macs, behind the three Dobby entry points the dylib uses.
//
// Dobby's x86_64 relocator copies a 32-bit conditional jump without correcting its
// displacement, and fails to notice. The client has one right after a hook site. This
// refuses any instruction it cannot move, and does so before the target is touched.
#if defined(__x86_64__)

#include "../util/log.h"
#include "../util/x64.h"

#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define NEAR_SPAN   0x7FF00000LL
#define NEAR_STEP   0x10000LL
#define STUB_SIZE   0x1000
#define PATCH_NEAR  5     // JMP rel32
#define PATCH_FAR   14    // JMP [RIP+0] and its 8-byte target
#define BRANCH_SCAN 0x600

int   DobbyHook(void *address, void *replace_call, void **origin_call);
int   DobbyInstrument(void *address, void (*pre_handler)(void *, void *));
void *DobbySymbolResolver(const char *image_name, const char *symbol_name);

typedef struct {
    uint8_t  *buf;
    uintptr_t at;       // address buf runs at
    size_t    len;
    int       failed;
} code_t;

static void emit(code_t *c, const void *bytes, size_t n) {
    if (c->len + n > STUB_SIZE) { c->failed = 1; return; }
    memcpy(c->buf + c->len, bytes, n);
    c->len += n;
}

static void emit8(code_t *c, uint8_t v)   { emit(c, &v, 1); }
static void emit32(code_t *c, int32_t v)  { emit(c, &v, 4); }
static void emit64(code_t *c, uint64_t v) { emit(c, &v, 8); }

static int rel32(uintptr_t next, uintptr_t target, int32_t *out) {
    int64_t d = (int64_t)(target - next);
    if (d < INT32_MIN || d > INT32_MAX) return 0;
    *out = (int32_t)d;
    return 1;
}

static void emit_jmp(code_t *c, uintptr_t target) {
    int32_t d;
    if (rel32(c->at + c->len + 5, target, &d)) {
        emit8(c, 0xE9);
        emit32(c, d);
        return;
    }
    emit(c, "\xFF\x25\0\0\0\0", 6);
    emit64(c, target);
}

static int falls_through(const x64_insn_t *i) {
    return !x64_is_ret(i) && !x64_is_jmp(i) && !x64_is_indirect_jmp(i);
}

static int is_padding(const uint8_t *p, size_t n) {
    while (n--) {
        if (*p != 0x90 && *p != 0xCC) return 0;
        p++;
    }
    return 1;
}

// Moves whole instructions from `src` until `need` bytes are covered. Returns how many
// bytes that took, or 0.
static size_t relocate(code_t *c, uintptr_t src, size_t need) {
    size_t total = 0;
    int open = 1;
    x64_insn_t i;

    for (uintptr_t pc = src; total < need; pc += i.len) {
        if (!open) {
            if (!is_padding((const uint8_t *)pc, need - total)) return 0;
            total = need;
            break;
        }
        if (!x64_decode(pc, &i)) return 0;
        total += i.len;
        open = falls_through(&i);
    }

    // A branch back into the bytes being replaced would land inside the patch.
    for (uintptr_t pc = src; pc < src + BRANCH_SCAN && x64_decode(pc, &i); pc += i.len) {
        if ((x64_is_jcc(&i) || x64_is_jmp(&i)) && i.target > src && i.target < src + total)
            return 0;
        // A jump or return that nothing earlier reaches past can end the function. The
        // scan only has to be generous, so it keeps going.
    }

    for (uintptr_t pc = src; pc < src + total; pc += i.len) {
        const uint8_t *raw = (const uint8_t *)pc;
        if (!x64_decode(pc, &i)) return 0;
        uintptr_t next = c->at + c->len;
        int32_t d;

        if (x64_is_call(&i)) {
            if (rel32(next + 5, i.target, &d)) {
                emit8(c, 0xE8);
                emit32(c, d);
            } else {
                emit(c, "\xFF\x15\x02\0\0\0\xEB\x08", 8);
                emit64(c, i.target);
            }
        } else if (x64_is_jmp(&i)) {
            emit_jmp(c, i.target);
            if (pc + i.len < src + total) break;   // padding follows
        } else if (x64_is_jcc(&i)) {
            if (rel32(next + 6, i.target, &d)) {
                emit8(c, 0x0F);
                emit8(c, (uint8_t)(0x80 | x64_cc(&i)));
                emit32(c, d);
            } else {
                emit8(c, (uint8_t)(0x70 | (x64_cc(&i) ^ 1)));
                emit8(c, 14);
                emit(c, "\xFF\x25\0\0\0\0", 6);
                emit64(c, i.target);
            }
        } else if (!i.map && i.op >= 0xE0 && i.op <= 0xE3) {
            return 0;                              // LOOP, JRCXZ
        } else if (i.base == X64_RIP) {
            if (!rel32(next + i.len, i.target, &d)) return 0;
            uint8_t moved[16];
            memcpy(moved, raw, i.len);
            memcpy(moved + i.disp_off, &d, 4);
            emit(c, moved, i.len);
        } else {
            emit(c, raw, i.len);
            if (!falls_through(&i) && pc + i.len < src + total) break;
        }
    }
    if (open) emit_jmp(c, src + total);
    return c->failed ? 0 : total;
}

// A page within rel32 reach of `site`. One page per hook, so that filling it never takes
// execute permission from another hook's code.
static uintptr_t alloc_near(uintptr_t site) {
    uintptr_t home = site & ~(uintptr_t)(NEAR_STEP - 1);
    for (int64_t off = NEAR_STEP; off < NEAR_SPAN; off += NEAR_STEP) {
        for (int up = 0; up < 2; up++) {
            if (!up && (uintptr_t)off > home) continue;
            mach_vm_address_t at = up ? home + (uintptr_t)off : home - (uintptr_t)off;
            if (at < 0x100000000ULL || at >= 0x7FFFFFE00000ULL) continue;
            if (mach_vm_allocate(mach_task_self(), &at, STUB_SIZE, VM_FLAGS_FIXED) == KERN_SUCCESS)
                return (uintptr_t)at;
        }
    }
    return 0;
}

static uintptr_t alloc_far(void) {
    mach_vm_address_t at = 0;
    return mach_vm_allocate(mach_task_self(), &at, STUB_SIZE, VM_FLAGS_ANYWHERE) == KERN_SUCCESS
               ? (uintptr_t)at : 0;
}

static int patch(uintptr_t site, const uint8_t *bytes, size_t n) {
    uintptr_t page = site & ~(uintptr_t)(STUB_SIZE - 1);
    size_t span = ((site + n - 1) & ~(uintptr_t)(STUB_SIZE - 1)) + STUB_SIZE - page;
    // Execute stays on throughout, since other threads may be running this page.
    if (mach_vm_protect(mach_task_self(), page, span, FALSE, VM_PROT_ALL | VM_PROT_COPY) != KERN_SUCCESS)
        return -1;

    if ((site & 7) + n <= 8) {
        uint64_t word, *slot = (uint64_t *)(site & ~(uintptr_t)7);
        memcpy(&word, slot, 8);
        memcpy((uint8_t *)&word + (site & 7), bytes, n);
        __atomic_store_n(slot, word, __ATOMIC_SEQ_CST);
    } else {
        // Park any arriving thread on a jump to itself while the tail is written.
        memcpy((void *)site, "\xEB\xFE", 2);
        __sync_synchronize();
        memcpy((void *)(site + 2), bytes + 2, n - 2);
        __sync_synchronize();
        memcpy((void *)site, bytes, 2);
    }
    sys_icache_invalidate((void *)site, n);
    mach_vm_protect(mach_task_self(), page, span, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    return 0;
}

static void emit_xmm(code_t *c, int store) {
    for (int r = 0; r < 16; r++) {
        if (r > 7) emit8(c, 0x44);
        emit8(c, 0x0F);
        emit8(c, store ? 0x11 : 0x10);             // MOVUPS
        emit8(c, (uint8_t)(0x84 | (r & 7) << 3));
        emit8(c, 0x24);
        emit32(c, r * 16);
    }
}

// Saves every register, calls handler(site, context), and loads the registers back, so
// the handler can change them. The context is np_x64_ctx_t.
static void emit_prehook(code_t *c, uintptr_t site, uintptr_t handler) {
    emit(c, "\x48\x8D\x64\x24\x80", 5);            // LEA RSP,[RSP-128], past the red zone
    emit8(c, 0x9C);                                // PUSHFQ
    for (int r = 15; r >= 0; r--) {
        if (r > 7) emit8(c, 0x41);
        emit8(c, (uint8_t)(0x50 | (r & 7)));       // PUSH
    }
    emit(c, "\x48\x89\xE6", 3);                    // MOV RSI,RSP
    emit(c, "\x48\x89\xE3", 3);                    // MOV RBX,RSP
    emit(c, "\x48\x81\xEC\x00\x01\x00\x00", 7);    // SUB RSP,256
    emit(c, "\x48\x83\xE4\xF0", 4);                // AND RSP,-16
    emit_xmm(c, 1);
    emit(c, "\x48\xBF", 2); emit64(c, site);       // MOV RDI,site
    emit(c, "\x48\xB8", 2); emit64(c, handler);    // MOV RAX,handler
    emit8(c, 0xFC);                                // CLD
    emit(c, "\xFF\xD0", 2);                        // CALL RAX
    emit_xmm(c, 0);
    emit(c, "\x48\x89\xDC", 3);                    // MOV RSP,RBX
    for (int r = 0; r < 16; r++) {
        if (r == X64_RSP) { emit(c, "\x48\x8D\x64\x24\x08", 5); continue; }
        if (r > 7) emit8(c, 0x41);
        emit8(c, (uint8_t)(0x58 | (r & 7)));       // POP
    }
    emit8(c, 0x9D);                                // POPFQ
    emit(c, "\x48\x8D\xA4\x24\x80\x00\x00\x00", 8);
}

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static int install(uintptr_t site, uintptr_t handler, int prehook, void **origin) {
    if (!site || !handler) return -1;

    uintptr_t page = alloc_near(site);
    size_t need = page ? PATCH_NEAR : PATCH_FAR;
    if (!page) page = alloc_far();
    if (!page) return -1;

    code_t c = { .buf = (uint8_t *)page, .at = page };
    if (prehook) {
        emit_prehook(&c, site, handler);
    } else {
        emit(&c, "\xFF\x25\0\0\0\0", 6);
        emit64(&c, handler);
    }
    uintptr_t moved = page + c.len;
    if (!relocate(&c, site, need) ||
        mprotect((void *)page, STUB_SIZE, PROT_READ | PROT_EXEC) != 0) {
        mach_vm_deallocate(mach_task_self(), page, STUB_SIZE);
        return -1;
    }
    sys_icache_invalidate((void *)page, c.len);

    uint8_t jump[PATCH_FAR];
    if (need == PATCH_NEAR) {
        int32_t d;
        if (!rel32(site + 5, page, &d)) return -1;
        jump[0] = 0xE9;
        memcpy(jump + 1, &d, 4);
    } else {
        memcpy(jump, "\xFF\x25\0\0\0\0", 6);
        memcpy(jump + 6, &page, 8);
    }

    // Another thread can arrive the moment the patch lands.
    void *was = origin ? *origin : NULL;
    if (origin) *origin = (void *)moved;
    if (patch(site, jump, need) != 0) {
        if (origin) *origin = was;
        mach_vm_deallocate(mach_task_self(), page, STUB_SIZE);
        return -1;
    }
    return 0;
}

int DobbyHook(void *address, void *replace_call, void **origin_call) {
    pthread_mutex_lock(&g_lock);
    int rc = install((uintptr_t)address, (uintptr_t)replace_call, 0, origin_call);
    pthread_mutex_unlock(&g_lock);
    return rc;
}

int DobbyInstrument(void *address, void (*pre_handler)(void *, void *)) {
    pthread_mutex_lock(&g_lock);
    int rc = install((uintptr_t)address, (uintptr_t)pre_handler, 1, NULL);
    pthread_mutex_unlock(&g_lock);
    return rc;
}

void *DobbySymbolResolver(const char *image_name, const char *symbol_name) {
    (void)image_name;
    return dlsym(RTLD_DEFAULT, symbol_name);
}

#endif // __x86_64__
