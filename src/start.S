.section .text.start,"ax",@progbits
.balign 16
.global _start
.type _start, %function
_start:
    mov x29, xzr
    mov x30, xzr
    mov x0, sp
    bl c_start
    brk #0
.size _start, .-_start

.section .text.syscall,"ax",@progbits
.balign 16
.global c_syscall
.global c_syscall_begin
.global c_syscall_end
.type c_syscall, %function
c_syscall_begin:
c_syscall:
    mov x8, x0
    mov x0, x1
    mov x1, x2
    mov x2, x3
    mov x3, x4
    mov x4, x5
    mov x5, x6
    svc #0
    ret
c_syscall_end:
.size c_syscall, .-c_syscall

.balign 16
.global c_probe_syscall
.type c_probe_syscall, %function
c_probe_syscall:
    mov x0, xzr
    mov x1, xzr
    mov x8, #17
    svc #0
    ret
.size c_probe_syscall, .-c_probe_syscall

.balign 16
.global c_sigreturn
.type c_sigreturn, %function
c_sigreturn:
    mov x8, #139
    svc #0
    brk #0
.size c_sigreturn, .-c_sigreturn

.balign 16
.global c_enter
.type c_enter, %function
c_enter:
    mov x16, x0
    mov sp, x1
    msr tpidr_el0, xzr
    mov x0, xzr
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    mov x4, xzr
    mov x5, xzr
    mov x6, xzr
    mov x7, xzr
    mov x8, xzr
    mov x9, xzr
    mov x10, xzr
    mov x11, xzr
    mov x12, xzr
    mov x13, xzr
    mov x14, xzr
    mov x15, xzr
    mov x17, xzr
    mov x18, xzr
    mov x19, xzr
    mov x20, xzr
    mov x21, xzr
    mov x22, xzr
    mov x23, xzr
    mov x24, xzr
    mov x25, xzr
    mov x26, xzr
    mov x27, xzr
    mov x28, xzr
    mov x29, xzr
    mov x30, xzr
    br x16
.size c_enter, .-c_enter

.section .note.GNU-stack,"",@progbits
