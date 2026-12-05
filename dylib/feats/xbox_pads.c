#include "xbox_pads.h"

#if defined(__x86_64__)

#include "../core/macho.h"
#include "../util/file.h"
#include "../util/log.h"
#include "../util/x64.h"

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Some generic pads with an Xbox layout report the USB id of a PlayStation controller, and
// nothing else tells them apart, so the user has to name them.
//
// Every function libSDL3 exports jumps through a pointer in its data. Those pointers are
// replaced, which Steam's calls go through and SDL's own do not: SDL keeps reading the pad
// with the right driver.

#define PADS_FILE    "xbox-controllers"
#define PADS_MAX     16
#define XBOX_VENDOR  0x045E
#define XBOX_PRODUCT 0x028E
#define XBOX_TYPE    2          // SDL_GAMEPAD_TYPE_XBOX360
#define XBOX_NAME    "Xbox 360 Controller"

typedef struct { uint8_t data[16]; } sdl_guid_t;

static struct { uint16_t vendor, product; } g_pads[PADS_MAX];
static int g_npads;

static uint16_t (*orig_pad_vendor)(void *);
static uint16_t (*orig_pad_product)(void *);
static int      (*orig_pad_type)(void *);
static uint16_t (*orig_id_vendor)(uint32_t);
static uint16_t (*orig_id_product)(uint32_t);
static int      (*orig_id_type)(uint32_t);
static const char *(*orig_pad_name)(void *);
static const char *(*orig_id_name)(uint32_t);
static const char *(*orig_id_pad_name)(uint32_t);
static void     (*orig_guid_info)(sdl_guid_t, uint16_t *, uint16_t *, uint16_t *, uint16_t *);

static int listed(uint16_t vendor, uint16_t product) {
    for (int i = 0; i < g_npads; i++)
        if (g_pads[i].vendor == vendor && g_pads[i].product == product) return 1;
    return 0;
}

static int pad_listed(void *pad)   { return listed(orig_pad_vendor(pad), orig_pad_product(pad)); }
static int id_listed(uint32_t id)  { return listed(orig_id_vendor(id), orig_id_product(id)); }

static uint16_t pad_vendor(void *p)   { return pad_listed(p) ? XBOX_VENDOR  : orig_pad_vendor(p); }
static uint16_t pad_product(void *p)  { return pad_listed(p) ? XBOX_PRODUCT : orig_pad_product(p); }
static int      pad_type(void *p)     { return pad_listed(p) ? XBOX_TYPE    : orig_pad_type(p); }
static uint16_t id_vendor(uint32_t i)  { return id_listed(i) ? XBOX_VENDOR  : orig_id_vendor(i); }
static uint16_t id_product(uint32_t i) { return id_listed(i) ? XBOX_PRODUCT : orig_id_product(i); }
static int      id_type(uint32_t i)    { return id_listed(i) ? XBOX_TYPE    : orig_id_type(i); }

static const char *pad_name(void *p)      { return pad_listed(p) ? XBOX_NAME : orig_pad_name(p); }
static const char *id_name(uint32_t i)     { return id_listed(i) ? XBOX_NAME : orig_id_name(i); }
static const char *id_pad_name(uint32_t i) { return id_listed(i) ? XBOX_NAME : orig_id_pad_name(i); }

static void guid_info(sdl_guid_t guid, uint16_t *vendor, uint16_t *product, uint16_t *version,
                      uint16_t *crc) {
    uint16_t v = 0, p = 0;
    orig_guid_info(guid, &v, &p, version, crc);
    if (listed(v, p)) {
        v = XBOX_VENDOR;
        p = XBOX_PRODUCT;
    }
    if (vendor) *vendor = v;
    if (product) *product = p;
}

static void read_list(void) {
    const char *home = np_home_dir();
    if (!home) return;
    char path[512];
    np_support_path(path, sizeof(path), home, PADS_FILE);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[128];
    while (g_npads < PADS_MAX && fgets(line, sizeof(line), f)) {
        unsigned vendor, product;
        if (sscanf(line, " %4x:%4x", &vendor, &product) != 2) continue;
        g_pads[g_npads].vendor = (uint16_t)vendor;
        g_pads[g_npads].product = (uint16_t)product;
        g_npads++;
    }
    fclose(f);
}

// The pointer an exported function jumps through, or NULL when it is not built that way.
static void **jump_slot(void *sdl, const char *name) {
    uintptr_t pc = (uintptr_t)dlsym(sdl, name);
    void **loaded = NULL;   // by "mov rax, [slot]" before a "jmp rax"
    for (int i = 0; pc && i < 6; i++) {
        x64_insn_t in;
        if (!x64_decode(pc, &in)) return NULL;
        if (x64_is_indirect_jmp(&in)) {
            if (in.mod == 3) return in.rm == X64_RAX ? loaded : NULL;
            return in.base == X64_RIP ? (void **)in.target : NULL;
        }
        if (x64_is_load_rip(&in) && in.reg == X64_RAX) loaded = (void **)in.target;
        if (in.op == 0xC3 || in.op == 0xE8) return NULL;
        pc += in.len;
    }
    return NULL;
}

void np_xbox_pads_install(void) {
    read_list();
    if (!g_npads) return;

    const struct mach_header_64 *mh = NULL;
    intptr_t slide = 0;
    char path[1024] = "";
    void *sdl = NULL;
    if (np_await_image("libSDL3.dylib", 1, &mh, &slide, path, sizeof(path)) == 0)
        sdl = dlopen(path, RTLD_NOLOAD | RTLD_LAZY);
    int (*version)(void) = sdl ? (int (*)(void))dlsym(sdl, "SDL_GetVersion") : NULL;
    if (!version) {
        NP_WARN("[pads] libSDL3 is not loaded, controllers keep their own type");
        return;
    }
    version();  // the first call into SDL fills the pointers in

    struct { const char *name; void *fn; void **orig; void **slot; } swaps[] = {
        { "SDL_GetGamepadVendor",         (void *)pad_vendor,  (void **)&orig_pad_vendor,  NULL },
        { "SDL_GetGamepadProduct",        (void *)pad_product, (void **)&orig_pad_product, NULL },
        { "SDL_GetGamepadType",           (void *)pad_type,    (void **)&orig_pad_type,    NULL },
        { "SDL_GetJoystickVendorForID",   (void *)id_vendor,   (void **)&orig_id_vendor,   NULL },
        { "SDL_GetJoystickProductForID",  (void *)id_product,  (void **)&orig_id_product,  NULL },
        { "SDL_GetGamepadTypeForID",      (void *)id_type,     (void **)&orig_id_type,     NULL },
        { "SDL_GetGamepadName",           (void *)pad_name,    (void **)&orig_pad_name,    NULL },
        { "SDL_GetGamepadNameForID",      (void *)id_pad_name, (void **)&orig_id_pad_name, NULL },
        { "SDL_GetJoystickNameForID",     (void *)id_name,     (void **)&orig_id_name,     NULL },
        { "SDL_GetJoystickGUIDInfo",      (void *)guid_info,   (void **)&orig_guid_info,   NULL },
    };
    const size_t n = sizeof(swaps) / sizeof(swaps[0]);

    // All or nothing: the replacements call each other's originals.
    for (size_t i = 0; i < n; i++) {
        swaps[i].slot = jump_slot(sdl, swaps[i].name);
        if (!swaps[i].slot || !*swaps[i].slot) {
            NP_WARN("[pads] %s is not as expected, controllers keep their own type", swaps[i].name);
            return;
        }
        *swaps[i].orig = *swaps[i].slot;
    }
    for (size_t i = 0; i < n; i++)
        __atomic_store_n(swaps[i].slot, swaps[i].fn, __ATOMIC_RELEASE);

    for (int i = 0; i < g_npads; i++)
        NP_LOG("[pads] %04x:%04x is an Xbox controller to Steam", g_pads[i].vendor, g_pads[i].product);
}

#else

void np_xbox_pads_install(void) {}

#endif
