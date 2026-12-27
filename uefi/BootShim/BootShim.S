/*
 * ARM32 BootShim for Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016).
 * Relocates SM_P350PKG_UEFI.fd to UEFI_BASE (0x80200000), ensures cache
 * coherency on Cortex-A53 in AArch32 SVC mode, and transfers execution.
 */
.code 32
.text
.globl _start

_start:
    /* Disable IRQ/FIQ in case previous stage left them unmasked */
    cpsid   if

    /* Locate embedded UEFI FD payload */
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

.align 4
_Payload:
