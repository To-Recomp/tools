@ 3ds-run: a thread for the system core (processor 1) of a higher priority than the main thread spins until the main thread sets a flag. On one core it would
@ starve the main thread for ever; beside the application core it does not. The spinning thread then exits the process with code 7.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mov r0, #0x18               @ CreateThread(priority 0x18, entry, arg, stack top, processor 1)
    ldr r1, =spinner
    mov r2, #0
    ldr r3, =0x0FFFD000
    mov r4, #1
    svc 0x08
    cmp r0, #0
    movne r0, #1
    bne exit_with
    ldr r0, =50000000           @ SleepThread(50 ms)
    mov r1, #0
    svc 0x0A
    ldr r5, =0x0FFFE000         @ the flag
    mov r0, #1
    str r0, [r5]
1:  ldr r0, =1000000            @ the spinner exits the process; if it does not, the test times out
    mov r1, #0
    svc 0x0A
    b 1b
exit_with:
    svc 0x03
    b exit_with

spinner:
    ldr r5, =0x0FFFE000
2:  ldr r0, [r5]
    cmp r0, #0
    beq 2b
    mov r0, #7
    svc 0x03
.balign 4
