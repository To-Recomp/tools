@ 3ds-run: two threads and the main thread each add 20000 to a shared word with LDREX/STREX; the semaphore counts the finished
@ threads. Exit 0 when the word is 60000 and the thread ids are 1 and 2.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mov r1, #0
    mov r2, #2
    svc 0x15                    @ CreateSemaphore(0, 2)
    mov r8, r1
    mov r0, #0x30               @ CreateThread(priority, entry, arg = semaphore, stack top)
    ldr r1, =thread_fn
    mov r2, r8
    ldr r3, =0x0FFFD000
    mov r4, #0
    svc 0x08
    cmp r0, #0
    movne r0, #1
    bne exit_with
    mov r9, r1
    mov r0, #0x30
    ldr r1, =thread_fn
    mov r2, r8
    ldr r3, =0x0FFFC800
    mov r4, #0
    svc 0x08
    cmp r0, #0
    movne r0, #2
    bne exit_with
    mov r10, r1
    bl add_loop                 @ the main thread contends as well
    mov r6, #2
1:  mov r0, r8                  @ wait twice on the semaphore, no timeout
    mvn r2, #0
    mvn r3, #0
    svc 0x24
    cmp r0, #0
    movne r0, #3
    bne exit_with
    subs r6, r6, #1
    bne 1b
    ldr r5, =0x0FFFE000
    ldr r0, [r5]
    ldr r1, =60000
    cmp r0, r1
    movne r0, #4
    bne exit_with
    mov r1, r9                  @ thread ids
    svc 0x37
    cmp r1, #1
    movne r0, #5
    bne exit_with
    mov r1, r10
    svc 0x37
    cmp r1, #2
    movne r0, #6
    bne exit_with
    mov r0, #0
exit_with:
    svc 0x03

add_loop:
    ldr r5, =0x0FFFE000
    ldr r6, =20000
1:  ldrex r1, [r5]
    add r1, r1, #1
    strex r2, r1, [r5]
    cmp r2, #0
    bne 1b
    subs r6, r6, #1
    bne 1b
    bx lr

thread_fn:                      @ r0 = semaphore
    push {r4, lr}
    mov r4, r0
    bl add_loop
    mov r1, r4                  @ ReleaseSemaphore(r1 = handle, r2 = 1)
    mov r2, #1
    svc 0x16
    svc 0x09                    @ ExitThread
.ltorg
.balign 4
