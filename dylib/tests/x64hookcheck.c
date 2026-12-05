// Checks core/x64_hook.c on code shaped like the client's hook sites.
#include <dlfcn.h>
#include <pthread.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int DobbyHook(void *, void *, void **);
int DobbyInstrument(void *, void (*)(void *, void *));
void *DobbySymbolResolver(const char *, const char *);
typedef struct { uint64_t r[16]; uint64_t flags; } ctx_t;

// f_gate: a call result tested then JE rel8, as at the oslist gate.
// f_near: load, test, JE rel32, as at the local redirect.
// f_rip : a RIP-relative load and a RIP-relative CMP with an immediate at entry.
// f_call: the site is itself a CALL. f_back: a loop back into the first five bytes.
__asm__(".text\n.p2align 4\n"
"_f_gate: push %rbp\n mov %rsp,%rbp\n mov %rdi,%rax\n.globl _s_gate\n_s_gate: test %rax,%rax\n je 1f\n test %rsi,%rsi\n mov $7,%eax\n pop %rbp\n ret\n1: mov $3,%eax\n pop %rbp\n ret\n"
"_f_near: mov %rdi,%rax\n.globl _s_near\n_s_near: mov 8(%rax),%esi\n test %esi,%esi\n .byte 0x0f,0x84\n .long 2f-.-4\n mov %esi,%eax\n ret\n .space 300,0x90\n2: mov $-9,%eax\n ret\n"
"_f_rip: mov _g_val(%rip),%eax\n cmpl $5,_g_val(%rip)\n jne 3f\n add $100,%eax\n3: ret\n"
"_f_callee: lea 1(%rdi),%rax\n ret\n"
"_f_call: push %rbp\n.globl _s_call\n_s_call: call _f_callee\n add $10,%rax\n pop %rbp\n ret\n"
"_f_back: xor %eax,%eax\n4: inc %eax\n cmp %edi,%eax\n jne 4b\n ret\n"
"_f_tiny: ret\n .byte 0x55,0x48,0x89,0xe5,0x5d,0xc3\n"
".data\n.globl _g_val\n_g_val: .long 5\n.text\n");
extern int f_gate(uint64_t, uint64_t), f_near(void *), f_rip(void), f_back(int);
extern uint64_t f_call(uint64_t); extern void f_tiny(void);
extern char s_gate, s_near, s_call;

static int bad, hits;
static void want(const char *what, long got, long expect) {
    printf("%s %-46s %ld (want %ld)\n", got == expect ? "ok  " : "FAIL", what, got, expect);
    bad += got != expect;
}
static void on_gate(void *a, void *c) { (void)a; hits++; ctx_t *x = c; if (!x->r[0]) x->r[0] = 1; }
static void on_near(void *a, void *c) { (void)a; hits++; ctx_t *x = c; uint32_t *t = (uint32_t *)x->r[0]; if (t[2] == 77) t[2] = 0; }
static void on_call(void *a, void *c) { (void)a; hits++; ctx_t *x = c; x->r[7] *= 2; }
static int (*o_rip)(void); static int h_rip(void) { return o_rip() + 1000; }
static int h_back(int n) { return n; }
static int (*o_spawn)(pid_t *, const char *, const posix_spawn_file_actions_t *, const posix_spawnattr_t *, char *const[], char *const[]);
static int n_spawn;
static int h_spawn(pid_t *p, const char *s, const posix_spawn_file_actions_t *f, const posix_spawnattr_t *a, char *const v[], char *const e[]) { n_spawn++; return o_spawn(p, s, f, a, v, e); }
static void *(*o_dlopen)(const char *, int); static int n_dlopen;
static void *h_dlopen(const char *p, int m) { n_dlopen++; return o_dlopen(p, m); }
static int (*o_execve)(const char *, char *const[], char *const[]); static int n_exec;
static int h_execve(const char *p, char *const a[], char *const e[]) { n_exec++; return o_execve(p, a, e); }

__attribute__((noinline)) static int busy(int a) { __asm__ volatile(""); return a * 3 + 1; }
static int (*o_busy)(int); static int h_busy(int a) { return o_busy(a); }
static volatile int stop; static long wrong, calls;
static void *spin(void *u) { (void)u; int (*volatile f)(int) = busy; while (!stop) { if (f(4) != 13) __sync_fetch_and_add(&wrong, 1); __sync_fetch_and_add(&calls, 1); } return NULL; }

int main(void) {
    extern char **environ;
    uint32_t tool[4] = {0, 0, 42, 0}, zero[4] = {0}, mark[4] = {0, 0, 77, 0};
    want("instrument: test + JE rel8", DobbyInstrument(&s_gate, on_gate), 0);
    want("  zero forced non-zero takes the other path", f_gate(0, 1), 7);
    want("  non-zero left alone", f_gate(5, 1), 7);
    want("instrument: JE rel32 right after the patch", DobbyInstrument(&s_near, on_near), 0);
    want("  branch not taken", f_near(tool), 42);
    want("  branch taken", f_near(zero), -9);
    want("  memory changed by the handler, branch taken", f_near(mark), -9);
    want("hook: RIP-relative load and compare", DobbyHook((void *)f_rip, (void *)h_rip, (void **)&o_rip), 0);
    want("  original still works", f_rip(), 1105);
    want("instrument: site is a CALL", DobbyInstrument(&s_call, on_call), 0);
    want("  argument register changed", (long)f_call(20), 51);
    want("handlers ran", hits, 6);
    void *o = NULL;
    want("refused: loop into the patched bytes", DobbyHook((void *)f_back, (void *)h_back, &o), -1);
    want("  function untouched", f_back(6), 6);
    want("refused: one-byte function with live code after", DobbyHook((void *)f_tiny, (void *)h_back, &o), -1);

    pthread_t t[4];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, spin, NULL);
    usleep(20000);
    want("hook while four threads run the function", DobbyHook((void *)busy, (void *)h_busy, (void **)&o_busy), 0);
    usleep(50000); stop = 1;
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    want("  wrong results", wrong, 0);

    want("hook: dlopen", DobbyHook(DobbySymbolResolver(NULL, "dlopen"), (void *)h_dlopen, (void **)&o_dlopen), 0);
    want("  dlopen works", dlopen("/usr/lib/libz.1.dylib", RTLD_LAZY) != NULL, 1);
    want("  dlopen seen", n_dlopen > 0, 1);
    want("hook: posix_spawn", DobbyHook(DobbySymbolResolver(NULL, "posix_spawn"), (void *)h_spawn, (void **)&o_spawn), 0);
    char *av[] = {"true", NULL}; pid_t pid = 0; int st = -1;
    want("  spawn works", posix_spawn(&pid, "/usr/bin/true", NULL, NULL, av, environ), 0);
    waitpid(pid, &st, 0);
    want("  child exit", st, 0); want("  spawn seen", n_spawn, 1);
    want("hook: execve", DobbyHook(DobbySymbolResolver(NULL, "execve"), (void *)h_execve, (void **)&o_execve), 0);
    want("  execve of a missing file fails cleanly", execve("/nonexistent", av, environ), -1);
    want("  execve seen", n_exec, 1);
    printf(bad ? "==> x64hookcheck: %d FAILED\n" : "==> x64hookcheck: all passed\n", bad);
    return bad != 0;
}
