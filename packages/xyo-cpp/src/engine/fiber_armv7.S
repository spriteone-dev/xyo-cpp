// AArch32 (ARMv7) fiber switch for AAPCS/VFP Linux/Android-style ELF.
// FiberRegs layout (must match fiber.hpp):
//   d8..d15 [0..63], r4..r11 [64..95], sp [96], lr [100].
.text
.syntax unified
.arch armv7-a
.fpu vfpv3-d16
.arm
.p2align 2
.globl xyo_fiber_switch
.type xyo_fiber_switch, %function
xyo_fiber_switch:
    // r0 = from, r1 = to
    vstmia r0, {d8-d15}
    add r2, r0, #64
    stmia r2, {r4-r11}
    str sp, [r0, #96]
    str lr, [r0, #100]

    add r2, r1, #96
    ldr sp, [r2]
    ldr lr, [r2, #4]
    vldmia r1, {d8-d15}
    add r2, r1, #64
    ldmia r2, {r4-r11}
    bx lr
.size xyo_fiber_switch, . - xyo_fiber_switch

.p2align 2
.globl xyo_fiber_trampoline
.type xyo_fiber_trampoline, %function
xyo_fiber_trampoline:
    mov r0, r4
    b xyo_fiber_main
.size xyo_fiber_trampoline, . - xyo_fiber_trampoline

.section .note.GNU-stack,"",%progbits
