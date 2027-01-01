/********************************************************************************
 * File: entry.S
 * Author: ppkantorski
 * Description:
 *   hbloaderSwitch2Enter (entry.h): enters one NRO with the homebrew loader ABI on its
 *   own stack and comes back to the loader when it returns or exits through libnx,
 *   with the loader's stack and callee-saved registers restored. __libnx_exception_entry
 *   hands an exception in the running NRO to ovllOverlayCrashed (main.c), which restarts
 *   the loader. Adapted from nx-hbloader/source/trampoline.s.
 *
 *   For the latest updates and contributions, visit the project's GitHub repository.
 *   (GitHub Repository: https://github.com/ppkantorski/nx-ovlloader)
 *
 *   Note: Please be aware that this notice cannot be altered or removed. It is a part
 *   of the project's documentation and must remain intact.
 *
 *  Licensed under ISC
 *  Copyright (c) 2017-2018 nx-hbloader Authors
 *  Copyright (c) 2026-2027 ppkantorski
 ********************************************************************************/

.section .text.hbloaderSwitch2Enter, "ax", %progbits
.align 2
.global hbloaderSwitch2Enter
.type hbloaderSwitch2Enter, %function
hbloaderSwitch2Enter:
    stp x29, x30, [sp, #-16]!
    stp x18, x19, [sp, #-16]!
    stp x20, x21, [sp, #-16]!
    stp x22, x23, [sp, #-16]!
    stp x24, x25, [sp, #-16]!
    stp x26, x27, [sp, #-16]!
    stp x28, x17, [sp, #-16]!
    stp d8, d9, [sp, #-16]!
    stp d10, d11, [sp, #-16]!
    stp d12, d13, [sp, #-16]!
    stp d14, d15, [sp, #-16]!

    adrp x9, .Lsaved_loader_sp
    add x9, x9, :lo12:.Lsaved_loader_sp
    mov x10, sp
    str x10, [x9]

    adrp x9, .Lactive_nro_entry
    str x2, [x9, :lo12:.Lactive_nro_entry]

    mov sp, x3
    blr x2

    adrp x9, .Lactive_nro_entry
    str xzr, [x9, :lo12:.Lactive_nro_entry]

    adrp x9, .Lsaved_loader_sp
    ldr x10, [x9, :lo12:.Lsaved_loader_sp]
    mov sp, x10

    ldp d14, d15, [sp], #16
    ldp d12, d13, [sp], #16
    ldp d10, d11, [sp], #16
    ldp d8, d9, [sp], #16
    ldp x28, x17, [sp], #16
    ldp x26, x27, [sp], #16
    ldp x24, x25, [sp], #16
    ldp x22, x23, [sp], #16
    ldp x20, x21, [sp], #16
    ldp x18, x19, [sp], #16
    ldp x29, x30, [sp], #16
    ret
.size hbloaderSwitch2Enter, . - hbloaderSwitch2Enter

.section .text.ovllRunOnStack, "ax", %progbits
.align 2
.global ovllRunOnStack
.type ovllRunOnStack, %function
ovllRunOnStack:
    stp x29, x30, [sp, #-32]!
    str x19, [sp, #16]
    mov x29, sp
    mov x19, sp
    mov sp, x1
    blr x0
    mov sp, x19
    ldr x19, [sp, #16]
    ldp x29, x30, [sp], #32
    ret
.size ovllRunOnStack, . - ovllRunOnStack

.section .text.__libnx_exception_entry, "ax", %progbits
.align 2
.global __libnx_exception_entry
.type __libnx_exception_entry, %function
__libnx_exception_entry:
    adrp x7, .Lactive_nro_entry
    ldr x7, [x7, :lo12:.Lactive_nro_entry]
    cbz x7, 1f
    /* The running overlay faulted. Its own handler could only end the process, which leaves
     * no overlay system until Ultrahand Reload, so the loader recovers instead
     * (ovllOverlayCrashed in main.c: kaiHEN restarts the loader). The first thread to fault
     * claims g_crashOnce and runs it on g_crashStack; it never returns. Any other thread
     * that faults meanwhile sleeps until the process ends. Nothing here runs unless an
     * overlay crashes. */
    adrp x8, g_crashOnce
    add x8, x8, :lo12:g_crashOnce
2:
    ldaxr w9, [x8]
    cbnz w9, 3f
    mov w9, #1
    stlxr w10, w9, [x8]
    cbnz w10, 2b
    adrp x8, g_crashStack
    add x8, x8, :lo12:g_crashStack
    add x8, x8, #0x4000
    mov sp, x8
    bl ovllOverlayCrashed
    b .
3:
    clrex
4:
    mov x0, #-1
    lsr x0, x0, #1  /* the longest sleep */
    svc 0x0B        /* svcSleepThread */
    b 4b
1:
    mov w0, #0xf801 /* KERNELRESULT(UnhandledUserInterrupt) */
    svc 0x28        /* svcReturnFromException */
.size __libnx_exception_entry, . - __libnx_exception_entry

.section .bss.hbloaderSwitch2Enter, "aw", %nobits
.align 3
.Lsaved_loader_sp:
    .skip 8
.Lactive_nro_entry:
    .skip 8
