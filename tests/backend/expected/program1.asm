.target cminus-reg-v1

.int v1

main:
    movn 10, r2
    store r2, [v1]
    load [v1], r2
    movn 2, r3
    add r2, r3, r1
    store r1, [v1]
    cjmp r1, L1, L2
L1:
    jmp L3
L2:
L3:
    halt
