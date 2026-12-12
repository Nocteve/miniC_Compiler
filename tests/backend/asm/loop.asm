# 向后跳转循环：v2 = 5 + 4 + 3 + 2 + 1 = 15，v1 递减到 0
.target cminus-reg-v1

.int v1
.int v2

main:
    movn 5, r1
    store r1, [v1]
    movn 0, r2
    store r2, [v2]
L1:
    load [v1], r3
    movn 0, r4
    eq r3, r4, r5
    cjmp r5, L2, L3
L3:
    load [v2], r6
    add r6, r3, r7
    store r7, [v2]
    movn 1, r8
    sub r3, r8, r9
    store r9, [v1]
    jmp L1
L2:
    halt
