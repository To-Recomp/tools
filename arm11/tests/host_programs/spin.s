@ 3ds-run: an endless loop is stopped by --timeout at a poll point.
.syntax unified
.arm
.globl _start
_start:
    b _start
.balign 4
