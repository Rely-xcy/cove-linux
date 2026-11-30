.section .text,"ax",@progbits
.balign 16
.global _start
.type _start, %function
_start:
    mov x0, sp
    bl probe_main
    brk #0
.size _start, .-_start

.balign 16
.global c_syscall
.type c_syscall, %function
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
.size c_syscall, .-c_syscall

.section .note.GNU-stack,"",@progbits
