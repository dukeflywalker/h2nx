/*
 * xbox_guest_regs.c - the thread entry for XBOX_GUEST_REGS
 * (xbox_guest_regs.h): the guest registers in CPU registers.
 *
 * h2nx: from SSX3NX's xboxrecomp/src/kernel/xbox_guest_regs.c (GPL-3.0),
 * after OpenTrickyNX's (GPL-3.0-only).
 */
#ifdef XBOX_GUEST_REGS_IN_CPU
/* A thread that runs guest code starts through this: x19-x26 zeroed like the
 * __thread copies, x27 = this thread's g_guest_ts, x28 = g_xbox_ram_host
 * (guest RAM's host base; 0 until the page map is made, which sets x28 on the
 * thread that makes it), and the caller's values
 * back on return, since whatever started the thread (pthread, libnx's crt0)
 * expects its callee-saved registers kept.
 *
 *   x0 = fn, x1 = arg  ->  fn(arg)
 */
__asm__(
    "    .text\n"
    "    .global xbox_guest_regs_call\n"
    "    .type   xbox_guest_regs_call, %function\n"
    "    .align  2\n"
    "xbox_guest_regs_call:\n"
    "    stp  x29, x30, [sp, #-160]!\n"
    "    mov  x29, sp\n"
    "    stp  x19, x20, [sp, #16]\n"
    "    stp  x21, x22, [sp, #32]\n"
    "    stp  x23, x24, [sp, #48]\n"
    "    stp  x25, x26, [sp, #64]\n"
    "    stp  x27, x28, [sp, #80]\n"
    "    stp  d8,  d9,  [sp, #96]\n"     /* xmm0-xmm7 (XBOX_XMM_REGS) */
    "    stp  d10, d11, [sp, #112]\n"
    "    stp  d12, d13, [sp, #128]\n"
    "    stp  d14, d15, [sp, #144]\n"
    /* x27 = &g_guest_ts of this thread, for the generated code */
    "    mov  x19, x0\n"
    "    mov  x20, x1\n"
    "    bl   xbox_guest_ts_self\n"
    "    mov  x27, x0\n"
#if defined(XBOX_FLAT_GUEST)
    "    adrp x28, g_xbox_flat_host\n"   /* the flat window (guest_pagemap.c) */
    "    ldr  x28, [x28, #:lo12:g_xbox_flat_host]\n"
#else
    "    adrp x28, g_xbox_ram_host\n"
    "    ldr  x28, [x28, #:lo12:g_xbox_ram_host]\n"
#endif
    "    mov  x0, x19\n"
    "    mov  x1, x20\n"
    "    mov  x16, x0\n"
    "    mov  x0, x1\n"
    "    mov  x19, xzr\n"
    "    mov  x20, xzr\n"
    "    mov  x21, xzr\n"
    "    mov  x22, xzr\n"
    "    mov  x23, xzr\n"
    "    mov  x24, xzr\n"
    "    mov  x25, xzr\n"
    "    mov  x26, xzr\n"
    "    movi v8.2d, #0\n"
    "    movi v9.2d, #0\n"
    "    movi v10.2d, #0\n"
    "    movi v11.2d, #0\n"
    "    movi v12.2d, #0\n"
    "    movi v13.2d, #0\n"
    "    movi v14.2d, #0\n"
    "    movi v15.2d, #0\n"
    "    blr  x16\n"
    "    ldp  d8,  d9,  [sp, #96]\n"
    "    ldp  d10, d11, [sp, #112]\n"
    "    ldp  d12, d13, [sp, #128]\n"
    "    ldp  d14, d15, [sp, #144]\n"
    "    ldp  x19, x20, [sp, #16]\n"
    "    ldp  x21, x22, [sp, #32]\n"
    "    ldp  x23, x24, [sp, #48]\n"
    "    ldp  x25, x26, [sp, #64]\n"
    "    ldp  x27, x28, [sp, #80]\n"
    "    ldp  x29, x30, [sp], #160\n"
    "    ret\n"
    "    .size   xbox_guest_regs_call, . - xbox_guest_regs_call\n");
#else
/* ISO C forbids an empty translation unit */
typedef int xbox_guest_regs_unused_t;
#endif
