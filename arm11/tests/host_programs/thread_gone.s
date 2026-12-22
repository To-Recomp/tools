@ 3ds-run: a thread that has ended is not in the thread dump of a timeout (its Cpu is gone), and the dump of the live ones works.
.syntax unified
.arch armv6k
.arm
.globl _start
_start:
    mov r0, #0x30               @ CreateThread(priority, entry, arg, stack top): the thread ends at once
    ldr r1, =thread_fn
    mov r2, #0
    ldr r3, =0x0FFFD000
    mov r4, #0
    svc 0x08
    ldr r0, =100000000          @ SleepThread(100 ms): the thread is surely gone
    mov r1, #0
    svc 0x0a
spin:
    b spin
thread_fn:
    mov r0, #0
    svc 0x09                    @ ExitThread
.ltorg
