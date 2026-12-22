@ 3ds-run: who a signal wakes. Two threads wait on one semaphore, then on one address arbiter word; the one that began to wait first has the lower
@ priority. 3dbrew (WaitSynchronization, ArbitrateAddress) and the kernel hand the object to the waiter of the highest priority first, whatever its
@ arrival. Also: ReleaseSemaphore past the maximum is "out of range" (0xE0E01BFD). Exit 0 on success.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    ldr r11, =0x0FFFE000        @ r11 + 0: how many threads woke; r11 + 4..: their markers in the order they woke; r11 + 0x100: the arbiter word (0)
    mov r1, #0
    mov r2, #10
    svc 0x15                    @ CreateSemaphore(0, 10)
    mov r8, r1
    svc 0x21                    @ CreateAddressArbiter
    mov r9, r1

    @ ---- the semaphore ----
    mov r2, r8
    ldr r1, =sem_t1             @ the first waiter: priority 0x28
    ldr r3, =0x0FFFD000
    mov r0, #0x28
    bl spawn_and_settle
    mov r2, r8
    ldr r1, =sem_t2             @ the second waiter: priority 0x20 (higher)
    ldr r3, =0x0FFFC000
    mov r0, #0x20
    bl spawn_and_settle
    mov r1, r8                  @ ReleaseSemaphore(handle in r1, count in r2): one thread may go
    mov r2, #1
    svc 0x16
    cmp r0, #0
    movne r0, #10
    bne exit_with
    bl settle
    ldr r0, [r11]
    cmp r0, #1
    movne r0, #11
    bne exit_with
    ldr r0, [r11, #4]
    cmp r0, #2                  @ the higher priority thread, not the first to wait
    movne r0, #12
    bne exit_with
    mov r1, r8
    mov r2, #1
    svc 0x16
    bl settle
    ldr r0, [r11]
    cmp r0, #2
    movne r0, #13
    bne exit_with
    ldr r0, [r11, #8]
    cmp r0, #1
    movne r0, #14
    bne exit_with

    @ ---- the address arbiter ----
    mov r0, #0
    str r0, [r11]
    mov r2, r9
    ldr r1, =arb_t1
    ldr r3, =0x0FFFB000
    mov r0, #0x28
    bl spawn_and_settle
    mov r2, r9
    ldr r1, =arb_t2
    ldr r3, =0x0FFFA000
    mov r0, #0x20
    bl spawn_and_settle
    mov r0, r9                  @ signal one waiter
    add r1, r11, #0x100
    mov r2, #0
    mov r3, #1
    svc 0x22
    bl settle
    ldr r0, [r11]
    cmp r0, #1
    movne r0, #20
    bne exit_with
    ldr r0, [r11, #4]
    cmp r0, #4
    movne r0, #21
    bne exit_with
    mov r0, r9
    add r1, r11, #0x100
    mov r2, #0
    mov r3, #1
    svc 0x22
    bl settle
    ldr r0, [r11]
    cmp r0, #2
    movne r0, #22
    bne exit_with
    ldr r0, [r11, #8]
    cmp r0, #3
    movne r0, #23
    bne exit_with

    @ ---- a semaphore released past its maximum ----
    mov r1, #0
    mov r2, #2
    svc 0x15
    mov r4, r1
    mov r1, r4
    mov r2, #3
    svc 0x16
    ldr r1, =0xE0E01BFD
    cmp r0, r1
    movne r0, #30
    bne exit_with
    mov r0, #0
exit_with:
    svc 0x03

@ CreateThread(priority r0, entry r1, arg r2, stack top r3), then let it run until it blocks
spawn_and_settle:
    push {lr}
    mov r4, #0
    svc 0x08
    cmp r0, #0
    movne r0, #1
    bne exit_with
    bl settle
    pop {pc}
settle:
    push {lr}
    ldr r0, =60000000           @ 60 ms
    mov r1, #0
    svc 0x0A
    pop {pc}

sem_t1:
    mov r5, #1
    b sem_body
sem_t2:
    mov r5, #2
sem_body:                       @ r0 = semaphore
    mvn r2, #0
    mvn r3, #0
    svc 0x24
    b record
arb_t1:
    mov r5, #3
    b arb_body
arb_t2:
    mov r5, #4
arb_body:                       @ r0 = arbiter: wait while the word is below 1
    ldr r1, =0x0FFFE100
    mov r2, #1
    mov r3, #1
    svc 0x22
record:
    ldr r1, =0x0FFFE000
    ldr r2, [r1]
    add r3, r1, r2, lsl #2
    str r5, [r3, #4]
    add r2, r2, #1
    str r2, [r1]
    svc 0x09
.ltorg
.balign 4
