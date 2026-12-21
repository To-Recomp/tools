@ 3ds-run: gsp::Gpu through the host: AcquireRight, RegisterInterruptRelayQueue (an event of the guest, the shared memory block), MapMemoryBlock,
@ the 60 Hz display interrupt (event signalled, PDC0 in the interrupt queue), a DisplayTransfer through the GX command queue answered with PPF.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mrc p15, 0, r4, c13, c0, 3
    adr r1, srvname
    svc 0x2D
    mov r5, r1
    ldr r0, =0x00010002         @ RegisterClient
    str r0, [r4, #0x80]
    mov r0, #0x20
    str r0, [r4, #0x84]
    mov r0, #0
    str r0, [r4, #0x88]
    mov r0, r5
    svc 0x32
    ldr r0, =0x00050100         @ GetServiceHandle("gsp::Gpu")
    str r0, [r4, #0x80]
    ldr r0, =0x3A707367
    str r0, [r4, #0x84]
    ldr r0, =0x7570473A
    str r0, [r4, #0x88]
    mov r0, #8
    str r0, [r4, #0x8C]
    mov r0, #0
    str r0, [r4, #0x90]
    mov r0, r5
    svc 0x32
    ldr r0, [r4, #0x84]
    cmp r0, #0
    movne r0, #1
    bne exit_with
    ldr r6, [r4, #0x8C]         @ gsp session
    mov r1, #0
    svc 0x17                    @ CreateEvent(oneshot) -> r1
    mov r7, r1
    ldr r0, =0x00160042         @ AcquireRight(0, current process)
    str r0, [r4, #0x80]
    mov r0, #0
    str r0, [r4, #0x84]
    str r0, [r4, #0x88]
    ldr r0, =0xFFFF8001
    str r0, [r4, #0x8C]
    mov r0, r6
    svc 0x32
    ldr r0, [r4, #0x84]
    cmp r0, #0
    movne r0, #2
    bne exit_with
    ldr r0, =0x00130042         @ RegisterInterruptRelayQueue(flags 1, event)
    str r0, [r4, #0x80]
    mov r0, #1
    str r0, [r4, #0x84]
    mov r0, #0
    str r0, [r4, #0x88]
    str r7, [r4, #0x8C]
    mov r0, r6
    svc 0x32
    ldr r0, [r4, #0x84]
    cmp r0, #0
    movne r0, #3
    bne exit_with
    ldr r0, [r4, #0x88]         @ thread index 0
    cmp r0, #0
    movne r0, #4
    bne exit_with
    ldr r8, [r4, #0x90]         @ the shared memory block
    mov r0, r8
    ldr r1, =0x10200000
    mov r2, #3
    mov r3, #3
    svc 0x1F                    @ MapMemoryBlock
    cmp r0, #0
    movne r0, #5
    bne exit_with
    mov r0, r7                  @ wait (at most 2 s) for the first display interrupt
    ldr r2, =2000000000
    mov r3, #0
    svc 0x24
    cmp r0, #0
    movne r0, #6
    bne exit_with
    ldr r9, =0x10200000
    ldrb r0, [r9, #1]           @ interrupt queue: at least PDC0 and PDC1
    cmp r0, #2
    movlo r0, #7
    blo exit_with
    ldrb r0, [r9, #0xC]
    cmp r0, #2                  @ the first is PDC0
    movne r0, #8
    bne exit_with
    mov r0, #0                  @ empty the interrupt queue
    strb r0, [r9, #1]
    add r10, r9, #0x800         @ GX queue of client 0: header, then command 0 at +0x20
    ldr r0, =0x03               @ DisplayTransfer
    str r0, [r10, #0x20]
    ldr r0, =0x14000000
    str r0, [r10, #0x24]
    ldr r0, =0x1F000000
    str r0, [r10, #0x28]
    ldr r0, =0x01E00190
    str r0, [r10, #0x2C]
    str r0, [r10, #0x30]
    mov r0, #0x1000
    str r0, [r10, #0x34]
    mov r0, #1
    strb r0, [r10, #1]          @ one command waiting
    ldr r0, =0x000C0000         @ TriggerCmdReqQueue
    str r0, [r4, #0x80]
    mov r0, r6
    svc 0x32
    ldrb r0, [r10, #1]          @ consumed
    cmp r0, #0
    movne r0, #9
    bne exit_with
    ldr r0, =0x00080082         @ FlushDataCache: plain success
    str r0, [r4, #0x80]
    mov r0, r6
    svc 0x32
    mov r0, #0
exit_with:
    svc 0x03
srvname: .asciz "srv:"
.ltorg
.balign 4
