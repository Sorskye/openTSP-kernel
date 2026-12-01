.global _start
.type _start, @function
.extern environ

_start:
    movl (%esp), %eax
    leal 4(%esp), %edx
    leal 8(%esp,%eax,4), %ecx
    movl %ecx, environ

    andl $-16, %esp
    subl $4, %esp
    pushl %ecx
    pushl %edx
    pushl %eax
    call main

    addl $16, %esp
    subl $12, %esp
    push %eax
    call exit

1:
    jmp 1b
