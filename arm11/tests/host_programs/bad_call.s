@ 3ds-run: an indirect call to an address that is not a recompiled function is a fatal error naming the address.
.syntax unified
.arm
.globl _start
_start:
    ldr r1, =0x00100200
    blx r1
    mov r0, #0
    svc 0x03
.ltorg
.balign 4
