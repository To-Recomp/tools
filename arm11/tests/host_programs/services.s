@ 3ds-run: ports and services. srv: connects and accepts RegisterClient; GetServiceHandle and every other port are reported as not
@ implemented with the command header. Exit 0 when the replies are the explicit "not found" error.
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
    svc 0x32                    @ SendSyncRequest
    cmp r0, #0
    movne r0, #2
    bne exit_with
    ldr r0, [r4, #0x84]         @ service result
    cmp r0, #0
    movne r0, #3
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
    cmp r0, #0
    movne r0, #4
    bne exit_with
    ldr r0, [r4, #0x84]
    ldr r1, =0xD88007FA
    cmp r0, r1
    movne r0, #5
    bne exit_with
    adr r1, acname
    svc 0x2D                    @ ConnectToPort("ac:u"): refused
    ldr r1, =0xD88007FA
    cmp r0, r1
    movne r0, #6
    bne exit_with
    mov r0, #0
exit_with:
    svc 0x03
srvname: .asciz "srv:"
acname: .asciz "ac:u"
.ltorg
.balign 4
