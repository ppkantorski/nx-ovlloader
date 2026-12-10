/********************************************************************************
 * File: entry.S
 * Author: ppkantorski
 * Description:
 *   hbloaderSwitch2Enter (entry.h): enters one NRO with the homebrew loader ABI on its
 *   own stack and comes back to the loader when it returns or exits through libnx,
 *   with the loader's stack and callee-saved registers restored. __libnx_exception_entry
 *   passes exceptions to the running NRO. Adapted from nx-hbloader/source/trampoline.s.
 *
 *   For the latest updates and contributions, visit the project's GitHub repository.
 *   (GitHub Repository: https://github.com/ppkantorski/nx-ovlloader)
 *
 *   Note: Please be aware that this notice cannot be altered or removed. It is a part
 *   of the project's documentation and must remain intact.
 *
 *  Licensed under ISC (see LICENSE.md)
 *  Copyright (c) 2017-2018 nx-hbloader Authors
 *  Copyright (c) 2026 ppkantorski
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

.section .text.__libnx_exception_entry, "ax", %progbits
.align 2
.global __libnx_exception_entry
.type __libnx_exception_entry, %function
__libnx_exception_entry:
    adrp x7, .Lactive_nro_entry
    ldr x7, [x7, :lo12:.Lactive_nro_entry]
    cbz x7, 1f
    br x7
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
