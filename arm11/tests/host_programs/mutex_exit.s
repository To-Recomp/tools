@ 3ds-run: a thread takes a mutex and exits without releasing it; the main thread, after the thread ended, takes the mutex
@ (the kernel releases the mutexes of an ending thread). Exit 0 when that wait succeeds within a second.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mov r1, #0
    svc 0x13                    @ CreateMutex(not locked)
    mov r8, r1
    mov r0, #0x30               @ CreateThread(priority, entry, arg = mutex, stack top)
    ldr r1, =thread_fn
    mov r2, r8
    ldr r3, =0x0FFFD000
    mov r4, #0
    svc 0x08
    cmp r0, #0
    movne r0, #1
    bne exit_with
    mov r0, r1                  @ wait for the thread to end
    mvn r2, #0
    mvn r3, #0
    svc 0x24
    cmp r0, #0
    movne r0, #2
    bne exit_with
    mov r0, r8                  @ the mutex is free again
    ldr r2, =1000000000
    mov r3, #0
    svc 0x24
    cmp r0, #0
    movne r0, #3
    bne exit_with
    mov r0, #0
exit_with:
    svc 0x03

thread_fn:                      @ r0 = mutex
    push {r4, lr}
    mvn r2, #0
    mvn r3, #0
    svc 0x24                    @ take it
    svc 0x09                    @ ExitThread without ReleaseMutex
.ltorg
.balign 4
