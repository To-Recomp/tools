@ 3ds-run: service HLE through srv:. RegisterClient, GetServiceHandle("fs:USER") hands out a session and fs:GetMediaType answers (2 = game card),
@ GetServiceHandle("soc:U") is the "service unavailable" answer (0xD8E06406), a name that is not a port is refused by svcConnectToPort.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mrc p15, 0, r4, c13, c0, 3  @ thread local storage: the command buffer is at +0x80
    adr r1, srvname
    svc 0x2D                    @ ConnectToPort("srv:")
    cmp r0, #0
    movne r0, #1
    bne exit_with
    mov r5, r1
    ldr r0, =0x00010002         @ srv:RegisterClient
    str r0, [r4, #0x80]
    mov r0, #0x20
    str r0, [r4, #0x84]
    mov r0, #0
    str r0, [r4, #0x88]
    mov r0, r5
    svc 0x32
    ldr r0, [r4, #0x84]
    cmp r0, #0
    movne r0, #2
    bne exit_with
    ldr r0, =0x00050100         @ srv:GetServiceHandle("fs:USER")
    str r0, [r4, #0x80]
    ldr r0, =0x553A7366
    str r0, [r4, #0x84]
    ldr r0, =0x00524553
    str r0, [r4, #0x88]
    mov r0, #7
    str r0, [r4, #0x8C]
    mov r0, #0
    str r0, [r4, #0x90]
    mov r0, r5
    svc 0x32
    ldr r0, [r4, #0x84]
    cmp r0, #0
    movne r0, #3
    bne exit_with
    ldr r6, [r4, #0x8C]         @ the fs:USER session
    ldr r0, =0x08680000         @ fs:GetMediaType
    str r0, [r4, #0x80]
    mov r0, r6
    svc 0x32
    ldr r0, [r4, #0x84]
    cmp r0, #0
    movne r0, #4
    bne exit_with
    ldr r0, [r4, #0x88]
    cmp r0, #2
    movne r0, #5
    bne exit_with
    ldr r0, =0x00050100         @ srv:GetServiceHandle("soc:U")
    str r0, [r4, #0x80]
    ldr r0, =0x3A636F73
    str r0, [r4, #0x84]
    ldr r0, =0x00000055
    str r0, [r4, #0x88]
    mov r0, #5
    str r0, [r4, #0x8C]
    mov r0, #0
    str r0, [r4, #0x90]
    mov r0, r5
    svc 0x32
    ldr r0, [r4, #0x84]
    ldr r1, =0xD8E06406
    cmp r0, r1
    movne r0, #6
    bne exit_with
    adr r1, acname
    svc 0x2D                    @ ConnectToPort("ac:u"): not a port
    ldr r1, =0xD88007FA
    cmp r0, r1
    movne r0, #7
    bne exit_with
    mov r0, #0
exit_with:
    svc 0x03
srvname: .asciz "srv:"
acname: .asciz "ac:u"
.ltorg
.balign 4
