@ 3ds-run: address arbiter. A wait with a timeout times out, a wait whose condition does not hold returns at once, a decrement-and-wait
@ with a timeout leaves the word decremented, and a signal from another thread wakes a waiting thread. Exit 0 on success.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    svc 0x21                    @ CreateAddressArbiter
    cmp r0, #0
    movne r0, #1
    bne exit_with
    mov r8, r1
    ldr r9, =0x0FFFE000         @ the word in the main stack region: 0
    mov r0, r8                  @ type 3: wait while word < 1, 30 ms: times out
    mov r1, r9
    mov r2, #3
    mov r3, #1
    ldr r4, =30000000
    mov r5, #0
    svc 0x22
    ldr r1, =0x09401BFE
    cmp r0, r1
    movne r0, #2
    bne exit_with
    mov r0, #5
    str r0, [r9]
    mov r0, r8                  @ type 1: word (5) is not less than 3: returns at once
    mov r1, r9
    mov r2, #1
    mov r3, #3
    svc 0x22
    cmp r0, #0
    movne r0, #3
    bne exit_with
    mov r0, r8                  @ type 4: word (5) < 6: decrement, wait 20 ms, time out
    mov r1, r9
    mov r2, #4
    mov r3, #6
    ldr r4, =20000000
    mov r5, #0
    svc 0x22
    ldr r1, =0x09401BFE
    cmp r0, r1
    movne r0, #4
    bne exit_with
    ldr r0, [r9]
    cmp r0, #4
    movne r0, #5
    bne exit_with
    mov r0, #0x30               @ a thread that signals after 50 ms
    ldr r1, =signal_fn
    mov r2, r8
    ldr r3, =0x0FFFD000
    mov r4, #0
    svc 0x08
    cmp r0, #0
    movne r0, #6
    bne exit_with
    mov r0, r8                  @ type 1: word (4) < 10: wait without a timeout until signalled
    mov r1, r9
    mov r2, #1
    mov r3, #10
    svc 0x22
    cmp r0, #0
    movne r0, #7
    bne exit_with
    mov r0, #0
exit_with:
    svc 0x03

signal_fn:                      @ r0 = arbiter
    push {r4, lr}
    mov r4, r0
    ldr r0, =50000000
    mov r1, #0
    svc 0x0A                    @ SleepThread(50 ms)
    mov r0, r4                  @ type 0: signal one waiter
    ldr r1, =0x0FFFE000
    mov r2, #0
    mov r3, #1
    svc 0x22
    svc 0x09
.ltorg
.balign 4
