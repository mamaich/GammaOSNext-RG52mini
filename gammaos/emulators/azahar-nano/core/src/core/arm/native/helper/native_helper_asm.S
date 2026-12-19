@ GammaOS: the helper's way into the guest and back out.
@ The block the guest is entered from: r0-r15 (r15 with bit 0 set for Thumb code), the flags
@ word for the status register, the floating point status, the read-only thread register (set
@ by a system call before this), the thread register the guest may write, d0-d15.
    .syntax unified
    .arch armv7-a
    .fpu vfpv3-d16
    .arm
    .text

    .global native_enter
    .type native_enter, %function
@ void native_enter(entry block, where to keep the host stack pointer)
@ Comes back when native_leave is run on this thread.
native_enter:
    push {r3-r11, lr}
    vpush {d8-d15}
    str sp, [r1]
    ldr r1, [r0, #76]               @ the thread register the guest may write
    mcr p15, 0, r1, c13, c0, 2
    add r2, r0, #80
    vldmia r2, {d0-d15}
    ldr r1, [r0, #68]
    vmsr fpscr, r1
    ldr r1, [r0, #64]
    msr cpsr_fs, r1
    @ Whatever exclusive access was begun on this host thread was another stretch's, maybe
    @ another guest thread's (a load that found its lock taken leaves the mark set, and a
    @ patched system call switches threads without the exception that would clear it): the
    @ store of a thread that comes back in the middle of its own must fail and be tried again.
    clrex
    ldmia r0, {r0-r15}

    .global native_leave
    .type native_leave, %function
@ Entered with the host stack pointer of native_enter in sp.
native_leave:
    vpop {d8-d15}
    pop {r3-r11, pc}

    .global native_clock_entry
    .type native_clock_entry, %function
@ From the trampoline of a patched clock read (system call 0x28): lr points at the trampoline's
@ fourth word, which puts the guest's lr back and goes on behind the call. Answers in r0 and r1
@ the emulated clock now: the stretch's start (clock_vars.base) and the host counter's ticks
@ since then at clock_vars.mul (16.16), plus the ticks of sleeps answered in the stretch
@ (clock_vars.slept), at most clock_vars.limit (the core's next event: the
@ clock does not pass it within a stretch, however long the host took), never below the last
@ answer (+1) and, short of the limit, CLOCK_READ_TICKS past it, and returns to the
@ trampoline. Every other register, the flags among them, is as the guest left it; no stack
@ and no floating point register is used.
    .equ CLOCK_READ_TICKS, 256   @ about a microsecond of the console's clock
native_clock_entry:
    ldr r0, =clock_save
    stmia r0, {r2-r5, r12}
    mrs r1, apsr
    str r1, [r0, #20]
    mrrc p15, 1, r2, r3, c14
    ldr r0, =clock_vars
    ldrd r4, r5, [r0]
    subs r2, r2, r4
    sbc r3, r3, r5
    cmp r3, #0
    mvnne r2, #0
    ldr r4, [r0, #24]
    umull r2, r3, r2, r4
    lsr r2, r2, #16
    orr r2, r2, r3, lsl #16
    lsr r3, r3, #16
    ldrd r4, r5, [r0, #8]
    adds r4, r4, r2
    adc r5, r5, r3
    adds r4, r4, #40
    adc r5, r5, #0
    ldrd r2, r3, [r0, #40]
    adds r4, r4, r2
    adc r5, r5, r3
    @ (a read costs the console time as well: each answer is at least CLOCK_READ_TICKS past the
    @ one before, so a loop that waits by reading the clock sees its time pass at the rate of
    @ its reads, not of the host's clock. Sonic Generations at fast forward: 125 percent with
    @ the host's rate alone against 247 with the recompiler.)
    ldrd r2, r3, [r0, #16]
    adds r2, r2, #CLOCK_READ_TICKS
    adc r3, r3, #0
    cmp r5, r3
    cmpeq r4, r2
    movlo r4, r2
    movlo r5, r3
    ldrd r2, r3, [r0, #32]
    cmp r5, r3
    cmpeq r4, r2
    movhi r4, r2
    movhi r5, r3
    ldrd r2, r3, [r0, #16]
    cmp r5, r3
    cmpeq r4, r2
    bhi 1f
    adds r4, r2, #1
    adc r5, r3, #0
1:
    strd r4, r5, [r0, #16]
    ldr r2, [r0, #28]
    add r2, r2, #1
    str r2, [r0, #28]
    mov r0, r4
    mov r1, r5
    ldr r2, =clock_save
    ldr r3, [r2, #20]
    msr APSR_nzcvqg, r3
    ldr r12, [r2, #16]
    ldr r5, [r2, #12]
    ldr r4, [r2, #8]
    ldr r3, [r2, #4]
    ldr r2, [r2]
    bx lr
    .ltorg

    .bss
    .align 3
clock_save:
    .space 24
    .text

    .global native_mutex_wait_entry
    .type native_mutex_wait_entry, %function
    .global native_mutex_release_entry
    .type native_mutex_release_entry, %function
@ From the trampoline of a patched mutex take (0x24, WaitSynchronization1) or release (0x14,
@ ReleaseMutex), lr pointing at the trampoline's fourth word (t[3]). The handle in r0 is looked
@ up in the emulator's table (shared mutex_* fields): a take of a free mutex or of one this
@ thread holds, or a release by the holder that is not the last hold while others wait, is done
@ on the table, noted in mutex_done for the emulator to do the same, and answered with r0 = 0;
@ the routine then returns to t[3], which puts the guest's lr back and goes on behind the call.
@ Anything else leaves the guest as every call does (native_call_entry), from the trampoline's
@ words 24-28. Every register but r0 and every flag is as the guest left it; the routine keeps
@ what it saves in the trampoline's words 16-23 (lr + 52 to lr + 80), the guest's stack is
@ not touched.
native_mutex_wait_entry:
    str r1, [lr, #56]
    mov r1, #0x24
    b native_mutex_common
native_mutex_release_entry:
    str r1, [lr, #56]
    mov r1, #0x14
native_mutex_common:
    str r0, [lr, #52]
    str r2, [lr, #60]
    str r3, [lr, #64]
    str r4, [lr, #68]
    str r5, [lr, #72]
    str r12, [lr, #76]
    mrs r2, apsr
    str r2, [lr, #80]
    ldr r2, =shared
    ldr r2, [r2]
    ldr r3, =native_mutex_offsets
    ldr r4, [r3]
    add r4, r2, r4
    ldr r5, [r4]
    cmp r5, #0
    beq 8f
    ldr r12, [r4, #8]
    add r5, r4, #12
1:
    cmp r12, #0
    beq 8f
    ldr r3, [r5]
    cmp r3, r0
    beq 2f
    add r5, r5, #16
    sub r12, r12, #1
    b 1b
2:
    ldr r3, =native_mutex_offsets
    ldr r3, [r3, #4]
    ldr r12, [r2, r3]
    cmp r12, #512
    bhs 9f
    ldr r3, [r4, #4]
    cmp r1, #0x24
    bne 4f
    ldr r0, [r5, #4]
    cmp r0, #0
    beq 3f
    ldr r0, [r5, #8]
    cmp r0, r3
    bne 9f
    ldr r0, [r5, #4]
3:
    add r0, r0, #1
    str r0, [r5, #4]
    str r3, [r5, #8]
    b 6f
4:
    ldr r0, [r5, #8]
    cmp r0, r3
    bne 9f
    ldr r0, [r5, #4]
    cmp r0, #0
    beq 9f
    cmp r0, #1
    bne 5f
    ldr r3, [r5, #12]
    cmp r3, #0
    bne 9f
    mov r3, #0
    str r3, [r5, #8]
5:
    sub r0, r0, #1
    str r0, [r5, #4]
6:
    ldr r3, =native_mutex_offsets
    ldr r0, [r3, #8]
    add r0, r2, r0
    add r0, r0, r12, lsl #3
    str r1, [r0]
    ldr r5, [lr, #52]
    str r5, [r0, #4]
    ldr r0, [r3, #4]
    add r12, r12, #1
    str r12, [r2, r0]
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    mov r0, #0
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    bx lr
8:
    @ (not a mutex of the table: a take of an event that is signalled now is answered too, a
    @ one-shot event cleared by it; noted with the take's number for the emulator)
    cmp r1, #0x24
    bne 9f
    ldr r3, =native_event_offsets
    ldr r4, [r3]
    add r4, r2, r4
    ldr r12, [r4]
    add r5, r4, #4
7:
    cmp r12, #0
    beq 9f
    ldr r3, [r5]
    cmp r3, r0
    beq 10f
    add r5, r5, #8
    sub r12, r12, #1
    b 7b
10:
    ldr r3, [r5, #4]
    tst r3, #2
    beq 9f
    tst r3, #4
    bicne r3, r3, #2
    strne r3, [r5, #4]
    ldr r3, =native_mutex_offsets
    ldr r12, [r3, #4]
    ldr r12, [r2, r12]
    cmp r12, #512
    bhs 9f
    b 6b
9:
    ldr r2, [lr, #8]
    str r2, [lr, #92]
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    ldr r0, [lr, #52]
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    add lr, lr, #84
    b native_call_entry
    .ltorg

    .global native_arbitrate_entry
    .type native_arbitrate_entry, %function
@ From the trampoline of a patched ArbitrateAddress (0x22), lr pointing at the trampoline's
@ fourth word, as for the routines around (same save area, same way out). A signal (r2 = 0) of
@ an arbiter in the emulator's table (shared arbiters) on an address no thread waits on (not in
@ shared arbiter_waits) wakes nobody and changes nothing in the kernel: answered with r0 = 0
@ and counted. Anything else leaves the guest as every call does.
native_arbitrate_entry:
    str r0, [lr, #52]
    str r1, [lr, #56]
    str r2, [lr, #60]
    str r3, [lr, #64]
    str r4, [lr, #68]
    str r5, [lr, #72]
    str r12, [lr, #76]
    mrs r3, apsr
    str r3, [lr, #80]
    cmp r2, #0
    bne 9f
    ldr r2, =shared
    ldr r2, [r2]
    ldr r3, =native_arbiter_offsets
    ldr r4, [r3]
    add r4, r2, r4
    ldr r12, [r4]
    add r5, r4, #4
1:
    cmp r12, #0
    beq 9f
    ldr r3, [r5], #4
    cmp r3, r0
    beq 2f
    sub r12, r12, #1
    b 1b
2:
    ldr r3, =native_arbiter_offsets
    ldr r4, [r3, #4]
    add r4, r2, r4
    ldr r12, [r4]
    add r5, r4, #4
3:
    cmp r12, #0
    beq 4f
    ldr r3, [r5], #4
    cmp r3, r1
    beq 9f
    sub r12, r12, #1
    b 3b
4:
    ldr r3, =native_arbiter_offsets
    ldr r4, [r3, #8]
    ldr r12, [r2, r4]
    add r12, r12, #1
    str r12, [r2, r4]
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    mov r0, #0
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    bx lr
9:
    ldr r2, [lr, #8]
    str r2, [lr, #92]
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    ldr r0, [lr, #52]
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    add lr, lr, #84
    b native_call_entry
    .ltorg

    .global native_event_clear_entry
    .type native_event_clear_entry, %function
    .global native_event_signal_entry
    .type native_event_signal_entry, %function
@ From the trampoline of a patched ClearEvent (0x19) or SignalEvent (0x18), lr pointing at the
@ trampoline's fourth word, as for the mutex routine above (same save area, same way out). The
@ handle in r0 is looked up in the emulator's event table (shared event_*): a clear, or a
@ signal of an event that is not busy (nobody waits, no HLE listener, not a pulse event), is
@ noted in mutex_done with the call's number for the emulator to do the same after the
@ stretch, and answered with r0 = 0. Anything else leaves the guest as every call does.
native_event_clear_entry:
    str r1, [lr, #56]
    mov r1, #0x19
    b native_event_common
native_event_signal_entry:
    str r1, [lr, #56]
    mov r1, #0x18
native_event_common:
    str r0, [lr, #52]
    str r2, [lr, #60]
    str r3, [lr, #64]
    str r4, [lr, #68]
    str r5, [lr, #72]
    str r12, [lr, #76]
    mrs r2, apsr
    str r2, [lr, #80]
    ldr r2, =shared
    ldr r2, [r2]
    ldr r3, =native_event_offsets
    ldr r4, [r3]
    add r4, r2, r4
    ldr r12, [r4]
    add r5, r4, #4
1:
    cmp r12, #0
    beq 9f
    ldr r3, [r5]
    cmp r3, r0
    beq 2f
    add r5, r5, #8
    sub r12, r12, #1
    b 1b
2:
    ldr r3, [r5, #4]
    cmp r1, #0x18
    bne 4f
    tst r3, #1
    bne 9f
    orr r3, r3, #2
    b 5f
4:
    bic r3, r3, #2
5:
    str r3, [r5, #4]
3:
    ldr r3, =native_mutex_offsets
    ldr r12, [r3, #4]
    ldr r12, [r2, r12]
    cmp r12, #512
    bhs 9f
    ldr r0, [r3, #8]
    add r0, r2, r0
    add r0, r0, r12, lsl #3
    str r1, [r0]
    ldr r5, [lr, #52]
    str r5, [r0, #4]
    ldr r0, [r3, #4]
    add r12, r12, #1
    str r12, [r2, r0]
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    mov r0, #0
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    bx lr
9:
    ldr r2, [lr, #8]
    str r2, [lr, #92]
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    ldr r0, [lr, #52]
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    add lr, lr, #84
    b native_call_entry
    .ltorg

    .global native_sleep_entry
    .type native_sleep_entry, %function
@ From the trampoline of a patched SleepThread (0x0A), lr pointing at the trampoline's fourth
@ word, as for the mutex routine (same save area, same way out). The nanoseconds in r0 (low)
@ and r1 (high) go to native_sleep_try, in C, which runs on this routine's own stack with the
@ guest's d0-d7 kept on it; when it answers, every register is as the guest left it (the call
@ gives nothing back) and the guest goes on behind the call. Otherwise the call leaves the
@ guest as every call does.
native_sleep_entry:
    str r0, [lr, #52]
    str r1, [lr, #56]
    str r2, [lr, #60]
    str r3, [lr, #64]
    str r4, [lr, #68]
    str r5, [lr, #72]
    str r12, [lr, #76]
    mrs r2, apsr
    str r2, [lr, #80]
    ldr r2, =sleep_save
    str lr, [r2]
    str sp, [r2, #4]
    ldr sp, =sleep_stack_top
    vpush {d0-d7}
    bl native_sleep_try
    vpop {d0-d7}
    ldr r2, =sleep_save
    ldr lr, [r2]
    ldr sp, [r2, #4]
    cmp r0, #0
    beq 9f
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    ldr r0, [lr, #52]
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    bx lr
9:
    ldr r2, [lr, #8]
    str r2, [lr, #92]
    ldr r2, [lr, #80]
    msr APSR_nzcvqg, r2
    ldr r0, [lr, #52]
    ldr r1, [lr, #56]
    ldr r2, [lr, #60]
    ldr r3, [lr, #64]
    ldr r4, [lr, #68]
    ldr r5, [lr, #72]
    ldr r12, [lr, #76]
    add lr, lr, #84
    b native_call_entry
    .ltorg

    .bss
    .align 3
sleep_save:
    .space 8
sleep_stack:
    .space 4096
sleep_stack_top:
    .text

    .global native_call_entry
    .type native_call_entry, %function
@ From the trampoline of a patched system call site: lr points at the trampoline's words
@ behind its three instructions: this routine's address, the call's number, the guest's lr,
@ the address the guest goes on at, and a word for the guest's r0. Puts the guest's registers
@ into the shared block (its context begins at byte 56: r0-r15, status at 120, floating point
@ status at 124, the writable thread register at 132, d0-d15 at 136), notes the call and
@ leaves the guest. (One body for two ways out: a system call, and code that computes with short
@ vectors, see native_fpscr_entry: `reason` is the stop the emulator is told.)
    .macro leave_guest reason
    str r0, [lr, #16]
    ldr r0, =shared
    ldr r0, [r0]
    add r0, r0, #60
    stmia r0, {r1-r12}
    sub r0, r0, #60
    ldr r1, [lr, #16]
    str r1, [r0, #56]
    ldr r1, [lr, #8]
    str r1, [r0, #112]
    str sp, [r0, #108]
    ldr r1, [lr, #12]
    str r1, [r0, #116]
    ldr r1, [lr, #4]
    str r1, [r0, #28]
    mov r1, #\reason
    str r1, [r0, #24]
    mrs r1, cpsr
    ldr r2, =0xF80F0000
    and r1, r1, r2
    orr r1, r1, #0x10
    str r1, [r0, #120]
    mrc p15, 0, r1, c13, c0, 2
    str r1, [r0, #132]
    add r2, r0, #136
    vstmia r2, {d0-d15}
    vmrs r1, fpscr
    str r1, [r0, #124]
    ldr r1, =in_guest
    mov r2, #0
    str r2, [r1]
    ldr r1, =host_sp
    ldr sp, [r1]
    b native_leave
    .endm

native_call_entry:
    leave_guest 1
    .ltorg

    .global native_vector_leave
    .type native_vector_leave, %function
native_vector_leave:
    leave_guest 6
    .ltorg

    .global native_fpscr_entry
    .type native_fpscr_entry, %function
@ From the trampoline of a patched write of the floating point status register (vmsr fpscr, Rt),
@ lr pointing at the trampoline's fourth word (t[3]) and the number of Rt in t[8]. The host CPU
@ has no short vectors: it ignores the vector length and stride a guest writes and would compute
@ the first element only, so the guest never runs as it is with them set.
@ A value without them is written and the guest goes on behind the instruction (back to t[3]).
@ A value with them: when the helper has its own copy of the code that follows, rewritten
@ element by element (t[9], made for the bits in t[10]; native_vector_build makes it at the
@ first call), the rest of the value is written and the copy runs (back to t[11], which jumps
@ there); when it has none, the guest leaves in front of the instruction and the recompiler
@ carries it on until the bits are clear again (native_vector_leave, from the words at t[24]).
@ Every register and flag is as the guest left it either way; the guest's stack is not touched.
native_fpscr_entry:
    str r0, [lr, #52]
    ldr r0, =fpscr_regs
    add r0, r0, #4
    stmia r0, {r1-r12}
    sub r0, r0, #4
    ldr r1, [lr, #52]
    str r1, [r0]
    str sp, [r0, #52]
    ldr r1, [lr, #8]                @ the guest's lr (t[5])
    str r1, [r0, #56]
    mrs r2, apsr
    ldr r1, [lr, #20]               @ which register is written (t[8])
    ldr r3, [r0, r1, lsl #2]
    tst r3, #0x00370000
    bne 2f
    vmsr fpscr, r3
1:
    msr APSR_nzcvqg, r2
    ldr r12, [r0, #48]
    ldr r3, [r0, #12]
    ldr r2, [r0, #8]
    ldr r1, [r0, #4]
    ldr r0, [r0]
    bx lr
2:
    and r1, r3, #0x00370000
    ldr r12, [lr, #24]              @ the copy (t[9])
    cmp r12, #0
    beq 4f
    ldr r12, [lr, #28]              @ the bits it was made for (t[10])
    cmp r1, r12
    bne 4f
3:
    bic r3, r3, #0x00370000
    vmsr fpscr, r3
    ldr r12, =shared
    ldr r12, [r12]
    ldr r1, =native_vector_offsets
    ldr r1, [r1]
    ldr r3, [r12, r1]
    add r3, r3, #1
    str r3, [r12, r1]
    add lr, lr, #32                 @ t[11]: the guest's lr back, then into the copy
    b 1b
4:
    ldr r1, =fpscr_keep
    str lr, [r1]
    str sp, [r1, #4]
    str r2, [r1, #8]
    str r3, [r1, #12]
    ldr sp, =sleep_stack_top
    vpush {d0-d7}
    sub r0, lr, #12
    mov r1, r3
    bl native_vector_build
    vpop {d0-d7}
    ldr r1, =fpscr_keep
    ldr lr, [r1]
    ldr sp, [r1, #4]
    ldr r2, [r1, #8]
    ldr r3, [r1, #12]
    cmp r0, #0
    ldr r0, =fpscr_regs
    bne 3b
    ldr r1, [lr, #8]
    str r1, [lr, #92]
    msr APSR_nzcvqg, r2
    ldr r12, [r0, #48]
    ldr r3, [r0, #12]
    ldr r2, [r0, #8]
    ldr r1, [r0, #4]
    ldr r0, [r0]
    add lr, lr, #84
    b native_vector_leave
    .ltorg

    .bss
    .align 3
fpscr_regs:
    .space 64
fpscr_keep:
    .space 16
    .text
