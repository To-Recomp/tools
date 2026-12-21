@ Control-flow test programs for test_e2e_flow.cpp. Assembled and linked at 0x00101000 by reference/assemble_flow.py into flow_programs.inc
@ (words and symbol addresses). Expected results are worked out by hand in the test next to each function.
.syntax unified
.arch armv6k
.text
.arm

@ r0 = 1 + 2 + ... + r0 (backward conditional branch)
.globl sum_loop
sum_loop:
    mov r1, #0
1:  add r1, r1, r0
    subs r0, r0, #1
    bne 1b
    mov r0, r1
    bx lr

@ r0 = 2 * r0
.globl twice
twice:
    add r0, r0, r0
    bx lr

@ r0 = twice(r0) + 1 (nested call, frame in the stack)
.globl call_twice_plus1
call_twice_plus1:
    push {r4, lr}
    bl twice
    add r0, r0, #1
    pop {r4, pc}

@ r0 = r0! (recursion)
.globl fact
fact:
    push {r4, lr}
    mov r4, r0
    cmp r0, #1
    movle r0, #1
    ble 1f
    sub r0, r0, #1
    bl fact
    mul r0, r0, r4
1:  pop {r4, pc}

@ the LR idiom with a conditional pair: add lr, pc, #4; beq A; bne B. r0 += 100 + (r1 == 0 ? 1 : 2); A changes the flags before it returns
.globl lr_pair
lr_pair:
    push {lr}
    cmp r1, #0
    add lr, pc, #4
    beq 1f
    bne 2f
    add r0, r0, #100
    pop {pc}
1:  add r0, r0, #1
    cmp r0, #200
    mov pc, lr
2:  add r0, r0, #2
    mov pc, lr

@ LR set far from the branch: add lr, pc, #8 before a dispatch; the target returns to .Lfar_cont. r0 = twice(r0) + 100
.globl lr_far
lr_far:
    push {lr}
    add lr, pc, #8
    mov pc, r1
    mov r0, #0
    mov r0, #0
.Lfar_cont:
    add r0, r0, #100
    pop {pc}

@ shared code inside the function that returns through LR: r0 += 100 + (r1 == 0 ? 1 : 10); the shared block changes the flags
.globl lr_shared
lr_shared:
    push {lr}
    cmp r1, #0
    add lr, pc, #12
    bne .Lshared
    add r0, r0, #1
    nop
    nop
.Lshared_cont:
    add r0, r0, #100
    pop {pc}
.Lshared:
    add r0, r0, #10
    cmp r0, #0
    mov pc, lr

@ shared code that tail-dispatches with the LR set before the branch to it: r0 = (r1 == 0 ? r0 + 1 : r2(r0)) + 100
.globl lr_shared_tail
lr_shared_tail:
    push {lr}
    cmp r1, #0
    add lr, pc, #12
    bne .Lshared_tail
    add r0, r0, #1
    nop
    nop
    add r0, r0, #100
    pop {pc}
.Lshared_tail:
    mov pc, r2

@ shared code that tail-jumps to a function popping the frame it pushed: r0 = (r1 == 0 ? r0 + 1 : r0 + 7) + 100
.globl lr_pop_cont
lr_pop_cont:
    push {lr}
    cmp r1, #0
    add lr, pc, #12
    bne .Lpop_shared
    add r0, r0, #1
    nop
    nop
    add r0, r0, #100
    pop {pc}
.Lpop_shared:
    push {lr}
    mov pc, r2

.globl pop_frame
pop_frame:
    add r0, r0, #7
    pop {pc}

@ LR computed in two steps (add lr, pc, #n; add lr, lr, #m) to the code after a dispatch to a function that returns there: r0 = twice(r0) + 100
.globl lr_two_steps
lr_two_steps:
    push {lr}
    add lr, pc, #4
    add lr, lr, #16
    mov pc, r1
    nop
    nop
    nop
    nop
    add r0, r0, #100
    pop {pc}

@ the code that sets LR runs into the entry of the next function, which returns to code after it: r0 = r0 + 7 + 100
.globl lr_fall
lr_fall:
    push {lr}
    add lr, pc, #8
.globl lr_fall_g
lr_fall_g:
    add r0, r0, #7
    mov pc, lr
    nop
    add r0, r0, #100
    pop {pc}

@ the LR idiom: mov lr, pc; then an indirect branch is a call, and execution continues after it
.globl lr_idiom_reg
lr_idiom_reg:
    push {lr}
    mov lr, pc
    mov pc, r1
    add r0, r0, #100
    pop {pc}

.globl lr_idiom_mem
lr_idiom_mem:
    push {lr}
    mov lr, pc
    ldr pc, [r1, #4]
    add r0, r0, #100
    pop {pc}

.globl lr_idiom_bx
lr_idiom_bx:
    push {lr}
    mov lr, pc
    bx r1
    add r0, r0, #100
    pop {pc}

.globl lr_idiom_b
lr_idiom_b:
    push {lr}
    mov lr, pc
    b twice
    add r0, r0, #100
    pop {pc}

.globl blx_reg
blx_reg:
    push {lr}
    blx r1
    add r0, r0, #100
    pop {pc}

.thumb
.thumb_func
.globl t_add3
t_add3:
    adds r0, r0, #3
    bx lr

.thumb_func
.globl t_sum_loop
t_sum_loop:
    movs r1, #0
1:  adds r1, r1, r0
    subs r0, r0, #1
    bne 1b
    movs r0, r1
    bx lr

@ Thumb calling ARM (BLX immediate) and Thumb (BL)
.thumb_func
.globl t_call_arm
t_call_arm:
    push {lr}
    blx twice
    adds r0, r0, #1
    pop {pc}

.thumb_func
.globl t_call_thumb
t_call_thumb:
    push {lr}
    bl t_add3
    adds r0, r0, #1
    pop {pc}

.arm
.balign 4
@ ldrls pc, [pc, r0, lsl #2] table of absolute addresses
.globl table_ldr
table_ldr:
    cmp r0, #3
    ldrls pc, [pc, r0, lsl #2]
    b 9f
    .word c0, c1, c2, c3
c0: mov r0, #10
    bx lr
c1: mov r0, #20
    bx lr
c2: mov r0, #30
    bx lr
c3: mov r0, #40
    bx lr
9:  mov r0, #99
    bx lr

@ addls pc, pc, r0, lsl #2 table of branches
.globl table_add
table_add:
    cmp r0, #2
    addls pc, pc, r0, lsl #2
    b 9f
    b e0
    b e1
    b e2
e0: mov r0, #1
    bx lr
e1: mov r0, #2
    bx lr
e2: mov r0, #3
    bx lr
9:  mov r0, #99
    bx lr

@ base register loaded from a literal address, entries loaded and branched to
.globl table_bx
table_bx:
    cmp r0, #2
    bhi 9f
    adr r2, tbl
    ldr r3, [r2, r0, lsl #2]
    bx r3
tbl: .word x0, x1, x2
x0: mov r0, #5
    bx lr
x1: mov r0, #6
    bx lr
x2: mov r0, #7
    bx lr
9:  mov r0, #99
    bx lr

@ a table of 40 entries: the switch is longer than any fixed formatting buffer
.globl table_big
table_big:
    cmp r0, #39
    ldrls pc, [pc, r0, lsl #2]
    b 9f
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39
    .word bc\n
    .endr
    .irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39
bc\n: mov r0, #100+\n
    bx lr
    .endr
9:  mov r0, #99
    bx lr

@ tail call by a direct branch, through a copy of LR, and through a pointer
.globl tail_b
tail_b:
    b twice

.globl tail_via_copy
tail_via_copy:
    mov r12, lr
    bl twice
    bx r12

.globl indirect_tail
indirect_tail:
    bx r1

@ the code of a function can lie below its entry: the entry branches back up
low_part:
    add r0, r0, #5
    bx lr
.globl entry_not_lowest
entry_not_lowest:
    mov r0, #7
    b low_part

@ falls into the next function
.globl fall_a
fall_a:
    add r0, r0, #1
.globl fall_b
fall_b:
    add r0, r0, #10
    bx lr

.globl call_indirect
call_indirect:
    push {lr}
    blx r1
    pop {pc}

.globl svc_call
svc_call:
    svc #0x42
    bx lr

.globl svc_unknown
svc_unknown:
    svc #0x99
    bx lr

.globl tls_read
tls_read:
    mrc p15, 0, r0, c13, c0, 3
    bx lr

.globl tidrw
tidrw:
    mcr p15, 0, r0, c13, c0, 2
    mrc p15, 0, r1, c13, c0, 2
    bx lr

.globl barriers
barriers:
    mcr p15, 0, r0, c7, c10, 5
    mcr p15, 0, r0, c7, c10, 4
    mcr p15, 0, r0, c7, c5, 4
    mcr p15, 0, r0, c7, c14, 1
    bx lr

.globl cond_return
cond_return:
    cmp r0, #0
    bxeq lr
    mov r0, #7
    bx lr

.globl cond_call
cond_call:
    push {lr}
    cmp r0, #0
    blne twice
    pop {pc}

.globl bkpt_fn
bkpt_fn:
    bkpt #5

.globl lit_jump
lit_jump:
    ldr pc, [pc, #-4]
    .word twice

.globl spin
spin:
    subs r0, r0, #1
    bne spin
    bx lr

.globl call_noreturn
call_noreturn:
    bl twice
    .word 0xe7f000f0        @ undecodable: the call does not return

.globl hints
hints:
    yield
    wfe
    wfi
    sev
    nop
    bx lr

@ PUSH of PC and a read of LR as a return address
.globl lr_value
lr_value:
    mov r0, lr
    bx lr

.balign 4
