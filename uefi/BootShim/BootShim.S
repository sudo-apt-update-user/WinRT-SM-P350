/*
 * ARM32 BootShim with Linux zImage header for Samsung Galaxy Tab A 8.0 with S Pen
 * (SM-P350 / gt5note8wifi / APQ8016).
 *
 * Exposes standard ARM32 zImage fields at offsets 0x24..0x2C so Qualcomm aboot
 * and lk2nd's dev_tree_appended() locate the appended DTB at exact offset
 * 0x100 + UEFI_SIZE, then relocates SM_P350PKG_UEFI.fd (starting at 0x100) to
 * UEFI_BASE (0x80200000), ensures cache coherency on Cortex-A53 in AArch32 SVC
 * mode, and transfers execution to PrePi.
 */
.code 32
.text
.globl _start

_start:
    /* 0x00: Branch over standard 64-byte Linux ARM32 zImage header */
    b       _RealStart
    .rept   8
    mov     r0, r0                   /* 0x04..0x20: ARM zImage NOP sled */
    .endr
    .word   0x016f2818               /* 0x24: ZIMAGE_MAGIC */
    .word   0x00000000               /* 0x28: zImage start (0) */
    .word   0x100 + UEFI_SIZE        /* 0x2C: DTB_OFFSET (end of BootShim + UEFI FD) */
    .word   0x04030201               /* 0x30: endianness indicator */
    .word   0x00000000               /* 0x34: reserved */
    .word   0x00000000               /* 0x38: guaranteed != ARM64 magic ("ARMd") */
    .word   0x00000000               /* 0x3C: reserved */

_RealStart:
    /* 0x40: Disable IRQ/FIQ in case previous stage left them unmasked */
    cpsid   if

    /* Locate embedded UEFI FD payload at offset 0x100 */
    adr     r0, _Payload
    ldr     r1, UefiBase
    cmp     r0, r1
    beq     _FlushAndJump
    ldr     r2, UefiSize

    /* Handle overlap safely if _Payload < UefiBase < _Payload + UefiSize */
    cmp     r0, r1
    bhi     _CopyForward
    add     r4, r0, r2
    cmp     r4, r1
    bls     _CopyForward

    /* Copy backward */
    add     r0, r0, r2
    add     r1, r1, r2
_CopyBackward:
    ldr     r3, [r0, #-4]!
    str     r3, [r1, #-4]!
    subs    r2, r2, #4
    bgt     _CopyBackward
    b       _FlushAndJump

_CopyForward:
    ldr     r3, [r0], #4
    str     r3, [r1], #4
    subs    r2, r2, #4
    bgt     _CopyForward

_FlushAndJump:
    /* Ensure relocated UEFI instructions are visible to I-cache */
    mov     r0, #0
    dsb     sy
    mcr     p15, 0, r0, c7, c5, 0    /* ICIALLU: Invalidate all I-caches */
    mcr     p15, 0, r0, c7, c5, 6    /* BPIALL: Invalidate branch predictors */
    dsb     sy
    isb

    /* Jump to UEFI PrePi entry at UEFI_BASE */
    ldr     r5, UefiBase
    bx      r5

.align 2
UefiBase:
    .word   UEFI_BASE
UefiSize:
    .word   UEFI_SIZE

/* Pad BootShim.bin to exactly 0x100 (256) bytes so _Payload is 8-byte aligned */
.space 0x100 - (. - _start), 0
_Payload:
