# 真、假两个 cjmp 分支：v1 = 10（真分支），v2 = 40（假分支）
.target cminus-reg-v1

.int v1
.int v2

main:
    movn 1, r1
    cjmp r1, L1, L2
L1:
    movn 10, r2
    store r2, [v1]
    jmp L3
L2:
    movn 20, r3
    store r3, [v1]
L3:
    movn 0, r4
    cjmp r4, L4, L5
L4:
    movn 30, r5
    store r5, [v2]
    jmp L6
L5:
    movn 40, r6
    store r6, [v2]
L6:
    halt
