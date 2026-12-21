@ 3ds-run: srv: EnableNotification returns a semaphore handle; GetServiceHandle("APT:U") is refused (exit 0) or, with --lenient,
@ answered with a session that refuses its commands (exit 3: bit 0 = handle obtained, bit 1 = the command was refused).
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mrc p15, 0, r4, c13, c0, 3
    adr r1, srvname
    svc 0x2D
    cmp r0, #0
    movne r0, #0x80
    bne exit_with
    mov r5, r1
    ldr r0, =0x00010002         @ RegisterClient
    str r0, [r4, #0x80]
    mov r0, #0x20
    str r0, [r4, #0x84]
    mov r0, #0
    str r0, [r4, #0x88]
    mov r0, r5
    svc 0x32
    ldr r0, =0x00020000         @ EnableNotification: result 0 and a semaphore handle in the reply
    str r0, [r4, #0x80]
    mov r0, r5
    svc 0x32
    ldr r0, [r4, #0x80]
    ldr r1, =0x00020042
    cmp r0, r1
    movne r0, #0x81
    bne exit_with
    ldr r0, [r4, #0x84]
    cmp r0, #0
    movne r0, #0x82
    bne exit_with
    ldr r1, [r4, #0x8C]         @ the semaphore: a wait with no timeout would block, a zero timeout times out
    mov r0, r1
    mov r2, #0
    mov r3, #0
    svc 0x24
    ldr r1, =0x09401BFE
    cmp r0, r1
    movne r0, #0x83
    bne exit_with
    ldr r0, =0x00050100         @ GetServiceHandle("APT:U")
    str r0, [r4, #0x80]
    ldr r0, =0x3A545041
    str r0, [r4, #0x84]
    ldr r0, =0x00000055
    str r0, [r4, #0x88]
    mov r0, #5
    str r0, [r4, #0x8C]
    mov r0, #0
    str r0, [r4, #0x90]
    mov r0, r5
    svc 0x32
    mov r6, #0                  @ r6 = result bits
    ldr r0, [r4, #0x84]
    cmp r0, #0
    bne exit_r6                 @ refused: exit 0
    orr r6, r6, #1
    ldr r7, [r4, #0x8C]         @ the session handle
    ldr r0, =0x00430040         @ a command to it
    str r0, [r4, #0x80]
    mov r0, r7
    svc 0x32
    ldr r0, [r4, #0x84]
    ldr r1, =0xD88007FA
    cmp r0, r1
    orreq r6, r6, #2
exit_r6:
    mov r0, r6
exit_with:
    svc 0x03
srvname: .asciz "srv:"
.ltorg
.balign 4
