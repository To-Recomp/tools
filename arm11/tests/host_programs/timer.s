@ 3ds-run: kernel timers. A one-shot timer set to 30 ms is not signalled after 5 ms, is after a wait of 1 s, and a one-shot clears itself when waited
@ on; a periodic timer (5 ms) signals again after each wait.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mov r1, #0
    svc 0x1A                    @ CreateTimer(one-shot)
    cmp r0, #0
    movne r0, #1
    bne exit_with
    mov r5, r1
    mov r0, r5                  @ SetTimer(timer, initial 30 ms, interval 0)
    mov r1, #0
    ldr r2, =30000000
    mov r3, #0
    mov r4, #0
    svc 0x1B
    cmp r0, #0
    movne r0, #2
    bne exit_with
    mov r0, r5                  @ wait 5 ms: times out
    ldr r2, =5000000
    mov r3, #0
    svc 0x24
    ldr r1, =0x09401BFE
    cmp r0, r1
    movne r0, #3
    bne exit_with
    mov r0, r5                  @ wait 1 s: signalled
    ldr r2, =1000000000
    mov r3, #0
    svc 0x24
    cmp r0, #0
    movne r0, #4
    bne exit_with
    mov r0, r5                  @ one-shot: cleared by the wait that took it
    ldr r2, =5000000
    mov r3, #0
    svc 0x24
    ldr r1, =0x09401BFE
    cmp r0, r1
    movne r0, #5
    bne exit_with
    mov r0, r5                  @ periodic: initial 5 ms, interval 5 ms
    ldr r1, =5000000
    ldr r2, =5000000
    mov r3, #0
    mov r4, #0
    svc 0x1B
    mov r6, #3
again:
    mov r0, r5
    ldr r2, =1000000000
    mov r3, #0
    svc 0x24
    cmp r0, #0
    movne r0, #6
    bne exit_with
    subs r6, r6, #1
    bne again
    mov r0, r5                  @ CancelTimer, then ClearTimer, then nothing more arrives
    svc 0x1C
    mov r0, r5
    svc 0x1D
    mov r0, r5
    ldr r2, =20000000
    mov r3, #0
    svc 0x24
    ldr r1, =0x09401BFE
    cmp r0, r1
    movne r0, #7
    bne exit_with
    mov r0, #0
exit_with:
    svc 0x03
.ltorg
.balign 4
