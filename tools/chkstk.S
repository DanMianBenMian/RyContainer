    .section .text,"xr"
    .global __chkstk
    .p2align 4
/* Windows x64 stack probe: RAX = frame size in bytes, RAX = frame size out.
 * Clang emits this call in the prologue BEFORE spilling argument registers,
 * so ALL registers except RAX must be preserved. */
__chkstk:
    pushq %r10
    pushq %r11
    movq %rsp, %r11
    movq %rax, %r10
1:
    subq $4096, %r11
    movq %r11, (%r11)
    subq $4096, %r10
    ja 1b
    popq %r11
    popq %r10
    ret
