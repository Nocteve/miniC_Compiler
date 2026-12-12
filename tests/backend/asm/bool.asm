# 一元与比较：not、eq、ne、le、ge、gt、lt
.target cminus-reg-v1

.int v1
.int v2

main:
    movn 0, r1
    not r1, r2
    store r2, [v1]
    movn 3, r3
    movn 3, r4
    eq r3, r4, r5
    store r5, [v2]
    movn 2, r6
    lt r6, r3, r7
    not r7, r8
    movn 1, r9
    movn 2, r10
    ne r9, r10, r11
    add r8, r11, r12
    store r12, [v1]
    halt
