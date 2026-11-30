.section .text,"ax",@progbits
.balign 16
.global _start
.type _start, %function
_start:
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

.balign 16
.global probe_restorer
.type probe_restorer, %function
probe_restorer:
    mov x8, #139
    svc #0
    brk #0
.size probe_restorer, .-probe_restorer

.section .note.GNU-stack,"",@progbits
