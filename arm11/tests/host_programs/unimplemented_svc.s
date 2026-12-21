@ 3ds-run: an SVC without an implementation is a fault that names it.
.syntax unified
.arm
.globl _start
_start:
    mov r0, #1
    svc 0x11                    @ GetCurrentProcessorNumber: not implemented
    mov r0, #0
    svc 0x03
.balign 4
