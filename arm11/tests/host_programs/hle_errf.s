@ 3ds-run: err:f. ThrowFatalError with a failure message: the host logs it and ends the process (exit status 71) instead of returning.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mrc p15, 0, r4, c13, c0, 3
    adr r1, errname
    svc 0x2D                    @ ConnectToPort("err:f")
    cmp r0, #0
    movne r0, #1
    bne exit_with
    mov r5, r1
    ldr r0, =0x00010800
    str r0, [r4, #0x80]
    mov r1, #0
    add r2, r4, #0x84
    mov r3, #32
zero:
    str r1, [r2], #4
    subs r3, r3, #1
    bne zero
    mov r0, #4                  @ FatalErrType: result failure
    str r0, [r4, #0x84]
    ldr r0, =0xC8804464         @ result code
    str r0, [r4, #0x88]
    ldr r0, =0x00100000         @ pc
    str r0, [r4, #0x8C]
    ldr r0, =0x6D6F6F62         @ "boom" at offset 0x20
    str r0, [r4, #0xA4]
    mov r0, r5
    svc 0x32
    mov r0, #5                  @ not reached
exit_with:
    svc 0x03
errname: .asciz "err:f"
.ltorg
.balign 4
