/*
 * Standalone ARM32 entry point for CPU1 Live SDCC1/GIC Framebuffer Tracer
 * Linked at fixed physical address 0x80100000 (inside EfiReservedMemoryType).
 *
 * CPU1 enters here in ARM state (MMU off, D-Cache off, IRQ/FIQ masked).
 */
    .syntax unified
    .arch armv7-a
    .arm
    .section .text.boot, "ax"
    .global _start

_start:
    /* Mask Asynchronous aborts, IRQ, FIQ — CPU1 never touches GICC */
    cpsid   aif

    /* Ensure MMU (bit 0) and D-Cache (bit 2) are OFF; flush & enable I-Cache (bit 12) */
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #(1 << 0)       /* M = 0 (MMU off, flat 1:1 physical) */
    bic     r0, r0, #(1 << 2)       /* C = 0 (D-Cache off, direct DRAM/MMIO) */
    bic     r0, r0, #(1 << 12)      /* I = 0 before ICIALLU */
    mcr     p15, 0, r0, c1, c0, 0
    dsb     sy
    isb

    mov     r1, #0
    mcr     p15, 0, r1, c7, c5, 0   /* ICIALLU: invalidate I-Cache */
    mcr     p15, 0, r1, c7, c5, 6   /* BPIALL: invalidate branch predictor */
    dsb     sy
    isb

    orr     r0, r0, #(1 << 12)      /* I = 1 (fast read-only instruction fetch) */
    mcr     p15, 0, r0, c1, c0, 0
    dsb     sy
    isb

    /* Dedicated 16 KB stack in EfiReservedMemoryType (0x80120000..0x80124000) */
    ldr     sp, =0x80124000

    /* Write immediate "CPU1" alive magic to shared handshake slot 0x80110000 */
    ldr     r0, =0x80110000
    ldr     r1, =0x43505531         /* "CPU1" */
    str     r1, [r0]
    dsb     sy

    bl      cpu1_trace_main

1:
    wfe
    b       1b
