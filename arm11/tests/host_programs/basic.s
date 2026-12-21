@ 3ds-run, honest SVCs: debug output, ticks, sleep, ControlMemory/QueryMemory, mutex, semaphore, event, handles, thread id, TLS.
@ Every failed check exits with its own code through exit_with; success exits with 7.
.syntax unified
.arch armv6k
.arm
.macro check_eq code
    movne r0, #\code
    bne exit_with
.endm
.globl _start
_start:
    adr r0, msg
    mov r1, #6
    svc 0x3D                    @ OutputDebugString("hello\n")
    svc 0x28                    @ GetSystemTick
    mov r4, r0
    ldr r0, =20000000           @ SleepThread(20 ms)
    mov r1, #0
    svc 0x0A
    svc 0x28
    cmp r0, r4                  @ the tick moved on (low word: no wrap in 20 ms)
    movls r0, #10
    bls exit_with
    @ ControlMemory commit 0x3000 bytes at the heap base, read/write
    mov r0, #3
    ldr r1, =0x08000000
    mov r2, #0
    ldr r3, =0x3000
    mov r4, #3
    svc 0x01
    cmp r0, #0
    check_eq 11
    ldr r5, =0x08000000
    cmp r1, r5
    check_eq 12
    mov r6, #0x55
    str r6, [r5, #0x800]
    ldr r7, [r5, #0x800]
    cmp r7, r6
    check_eq 13
    @ QueryMemory: base, size, permission, state (private)
    ldr r2, =0x08001000
    svc 0x02
    cmp r0, #0
    check_eq 14
    ldr r5, =0x08000000
    cmp r1, r5
    check_eq 15
    ldr r5, =0x3000
    cmp r2, r5
    check_eq 16
    cmp r3, #3
    check_eq 17
    cmp r4, #5
    check_eq 18
    @ free the last page: it becomes unmapped
    mov r0, #1
    ldr r1, =0x08002000
    mov r2, #0
    ldr r3, =0x1000
    svc 0x01
    cmp r0, #0
    check_eq 19
    ldr r2, =0x08002000
    svc 0x02
    cmp r4, #0
    check_eq 20
    @ mutex: create unlocked, acquire, release
    mov r1, #0
    svc 0x13
    cmp r0, #0
    check_eq 21
    mov r8, r1
    mov r0, r8
    mov r2, #0
    mov r3, #0
    svc 0x24
    cmp r0, #0
    check_eq 22
    mov r0, r8
    svc 0x14
    cmp r0, #0
    check_eq 23
    @ semaphore (initial 1, max 2): one wait succeeds, the next times out, release returns the previous count
    mov r1, #1
    mov r2, #2
    svc 0x15
    cmp r0, #0
    check_eq 24
    mov r9, r1
    mov r0, r9
    mov r2, #0
    mov r3, #0
    svc 0x24
    cmp r0, #0
    check_eq 25
    mov r0, r9
    mov r2, #0
    mov r3, #0
    svc 0x24
    ldr r5, =0x09401BFE
    cmp r0, r5
    check_eq 26
    mov r1, r9
    mov r2, #1
    svc 0x16
    cmp r0, #0
    check_eq 27
    cmp r1, #0
    check_eq 28
    @ one-shot event: signalled once, waited once, then times out
    mov r1, #0
    svc 0x17
    mov r10, r1
    mov r0, r10
    svc 0x18
    mov r0, r10
    mov r2, #0
    mov r3, #0
    svc 0x24
    cmp r0, #0
    check_eq 29
    mov r0, r10
    mov r2, #0
    mov r3, #0
    svc 0x24
    ldr r5, =0x09401BFE
    cmp r0, r5
    check_eq 30
    mov r0, r10
    svc 0x23                    @ CloseHandle
    cmp r0, #0
    check_eq 31
    mov r0, r10
    svc 0x23                    @ closing it again is an error
    cmp r0, #0
    moveq r0, #32
    beq exit_with
    @ the current thread has id 0
    ldr r1, =0xFFFF8000
    svc 0x37
    cmp r0, #0
    check_eq 33
    cmp r1, #0
    check_eq 34
    @ thread local storage
    mrc p15, 0, r0, c13, c0, 3
    ldr r1, =0x1FF82000
    cmp r0, r1
    check_eq 35
    mov r0, #7
exit_with:
    svc 0x03                    @ ExitProcess(r0)
msg: .ascii "hello\n"
.ltorg
.balign 4
