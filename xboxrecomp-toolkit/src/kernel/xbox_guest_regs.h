/*
 * xbox_guest_regs.h - the guest x86 registers in host CPU registers.
 *
 * h2nx: from SSX3NX's xboxrecomp/src/kernel/xbox_guest_regs.h (GPL-3.0),
 * which follows OpenTrickyNX's (GPL-3.0-only); the per-thread block below is
 * this toolkit's set of guest state.
 *
 * The translated code reads and writes eax..esp as the globals g_eax..g_esp,
 * and every x87 instruction touches g_fp_top. By default they are __thread
 * variables (xbox_memory_layout.c): every access goes through the thread
 * pointer -- on the Switch (-mtp=soft) a call to __aarch64_read_tp, 44% of
 * all calls in the game's code -- and since any guest memory store may alias
 * them, the compiler reloads them after each one.
 *
 * With XBOX_GUEST_REGS (GCC on AArch64) they are global register variables
 * instead, pinned to callee-saved registers:
 *
 *     w19 eax   w20 ecx   w21 edx   w22 ebx   w23 esi   w24 edi   w25 esp
 *     w26 the x87 stack top          x27 this thread's guest state block
 *     v8-v15 xmm0-xmm7 (XBOX_XMM_REGS)
 *     x28 guest RAM's host base (the page map's fast path)
 *
 * Each OS thread has its own register file, so they stay per-thread like the
 * __thread copies. The build force-includes this header into every C file
 * (nx/CMakeLists.txt), so none of our code uses those registers for anything
 * else; the libraries we link (libnx, newlib, SDL, Mesa) see ordinary
 * callee-saved registers and preserve them.
 *
 * What changes with them:
 *  - a thread that may run guest code starts through xbox_guest_regs_call(),
 *    which zeroes them (the __thread copies started at 0), points x27 at the
 *    thread's block, and restores the caller's x19-x27 on return
 *    (win32_compat.c's thread trampolines, fb_present_nx.c's game thread);
 *  - longjmp() restores them to their setjmp() values, so
 *    recomp_guest_longjmp puts the current guest values in the jmp_buf;
 *  - their address cannot be taken (the watchdog's register view is off).
 * -DH2NX_GUEST_REGS=OFF at configure time goes back to __thread.
 */
#ifndef XBOX_GUEST_REGS_H
#define XBOX_GUEST_REGS_H

#if defined(XBOX_GUEST_REGS) && defined(__aarch64__) && defined(__GNUC__) && !defined(__clang__) \
    && !defined(__cplusplus) && !defined(__ASSEMBLER__)
#define XBOX_GUEST_REGS_IN_CPU 1

/* No system header here: this is included ahead of a file's own
 * _GNU_SOURCE and the like. __UINT32_TYPE__ is uint32_t's type. */
register __UINT32_TYPE__ g_eax __asm__("w19");
register __UINT32_TYPE__ g_ecx __asm__("w20");
register __UINT32_TYPE__ g_edx __asm__("w21");
register __UINT32_TYPE__ g_ebx __asm__("w22");
register __UINT32_TYPE__ g_esi __asm__("w23");
register __UINT32_TYPE__ g_edi __asm__("w24");
register __UINT32_TYPE__ g_esp __asm__("w25");
register int g_fp_top __asm__("w26");
/* h2nx: guest RAM's host base (g_xbox_ram_host, the page map's fast path)
 * on threads that run guest code -- the generated code's every RAM access
 * reloaded it from memory (recomp_types.h xbox_fast_host). Set by
 * xbox_guest_regs_call, and on the game thread by xbox_PagemapInit, which
 * runs there before any guest code. */
register __UINTPTR_TYPE__ g_xbox_ram_base_reg __asm__("x28");

/* fn(arg) with the guest registers zeroed, x27 = this thread's g_guest_ts,
 * x28 = g_xbox_ram_host, and the caller's x19-x28 back afterwards
 * (xbox_guest_regs.c). */
void *xbox_guest_regs_call(void *(*fn)(void *), void *arg);

/*
 * The rest of the per-thread guest state in one __thread block (g_guest_ts,
 * xbox_memory_layout.c) instead of a __thread variable each, so it costs one
 * thread-pointer lookup per thread instead of one per access. x27 holds the
 * block's address on every thread that runs guest code (set by
 * xbox_guest_regs_call), and the translated code (RECOMP_GENERATED_CODE,
 * recomp_types.h) reaches it with a plain load off x27. Everything else -- the
 * runtime, host threads that never set x27 -- goes through the __thread name:
 * the same storage, so the two always agree.
 */
#define XBOX_GUEST_TS_IN_BLOCK 1

/* Kept identical to recomp_types.h / xbox_memory_layout.h (same guards). */
#ifndef RECOMP_MMX_DEFINED
#define RECOMP_MMX_DEFINED
typedef union RecompMmx {
    __INT8_TYPE__   b[8];
    __UINT8_TYPE__  ub[8];
    __INT16_TYPE__  w[4];
    __UINT16_TYPE__ uw[4];
    __INT32_TYPE__  d[2];
    __UINT32_TYPE__ ud[2];
    __UINT64_TYPE__ q;
} RecompMmx;
#endif
/* h2nx: XBOX_XMM_REGS (CMake H2NX_XMM_REGS): the guest's XMM registers are
 * v8-v15, whole. The libraries keep those registers' low halves, as any
 * AArch64 callee must, and only those: across a call into one the upper three
 * lanes may be lost. x86 code keeps nothing in XMM registers across a call it
 * does not know either, so this matters only for what the translated code
 * itself calls in mid-function; of that only newlib's fmod, ldexp and the
 * range reduction of very large angles use them (checked 2026-12-10). The
 * kernel keeps all of v8-v15 across an svc. */
#if defined(XBOX_XMM_REGS)
#define XBOX_XMM_IN_CPU 1
#define RECOMP_XMM_DEFINED
typedef float RecompXmm __attribute__((vector_size(16)));
register RecompXmm g_xmm0 __asm__("v8");
register RecompXmm g_xmm1 __asm__("v9");
register RecompXmm g_xmm2 __asm__("v10");
register RecompXmm g_xmm3 __asm__("v11");
register RecompXmm g_xmm4 __asm__("v12");
register RecompXmm g_xmm5 __asm__("v13");
register RecompXmm g_xmm6 __asm__("v14");
register RecompXmm g_xmm7 __asm__("v15");
#endif
#ifndef RECOMP_XMM_DEFINED
#define RECOMP_XMM_DEFINED
typedef union RecompXmm {
    float           f[4];
    double          d[2];
    __UINT32_TYPE__ u[4];
    __INT32_TYPE__  i[4];
    __UINT64_TYPE__ q[2];
} RecompXmm;
#endif

typedef struct xbox_guest_ts {
    double          fp_stack[8];
    __UINT32_TYPE__ ebp, seh_ebp, fs_base, eflags, mxcsr;
    int             fp_cmp, df;
    __UINT16_TYPE__ fp_cc, fp_control_word;
    RecompXmm       xmm[8];
    RecompMmx       mm[8];
} xbox_guest_ts;

extern __thread xbox_guest_ts g_guest_ts;           /* the storage, any thread */
register xbox_guest_ts *g_guest_tsr __asm__("x27"); /* &g_guest_ts on guest threads */
xbox_guest_ts *xbox_guest_ts_self(void);

/* recomp_types.h switches the generated code to (*g_guest_tsr). */
#define XBOX_GUEST_TS g_guest_ts
#define g_fp_stack        (XBOX_GUEST_TS.fp_stack)
#define g_ebp             (XBOX_GUEST_TS.ebp)
#define g_seh_ebp         (XBOX_GUEST_TS.seh_ebp)
#define g_fs_base         (XBOX_GUEST_TS.fs_base)
#define g_eflags          (XBOX_GUEST_TS.eflags)
#define g_mxcsr           (XBOX_GUEST_TS.mxcsr)
#define g_fp_cmp          (XBOX_GUEST_TS.fp_cmp)
#define g_df              (XBOX_GUEST_TS.df)
#define g_fp_cc           (XBOX_GUEST_TS.fp_cc)
#define g_fp_control_word (XBOX_GUEST_TS.fp_control_word)
#if !defined(XBOX_XMM_IN_CPU)
#define g_xmm0 (XBOX_GUEST_TS.xmm[0])
#define g_xmm1 (XBOX_GUEST_TS.xmm[1])
#define g_xmm2 (XBOX_GUEST_TS.xmm[2])
#define g_xmm3 (XBOX_GUEST_TS.xmm[3])
#define g_xmm4 (XBOX_GUEST_TS.xmm[4])
#define g_xmm5 (XBOX_GUEST_TS.xmm[5])
#define g_xmm6 (XBOX_GUEST_TS.xmm[6])
#define g_xmm7 (XBOX_GUEST_TS.xmm[7])
#endif
#define g_mm0 (XBOX_GUEST_TS.mm[0])
#define g_mm1 (XBOX_GUEST_TS.mm[1])
#define g_mm2 (XBOX_GUEST_TS.mm[2])
#define g_mm3 (XBOX_GUEST_TS.mm[3])
#define g_mm4 (XBOX_GUEST_TS.mm[4])
#define g_mm5 (XBOX_GUEST_TS.mm[5])
#define g_mm6 (XBOX_GUEST_TS.mm[6])
#define g_mm7 (XBOX_GUEST_TS.mm[7])

#endif
#endif /* XBOX_GUEST_REGS_H */
