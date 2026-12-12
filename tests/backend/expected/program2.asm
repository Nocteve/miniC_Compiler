.target cminus-reg-v1

.int v1
.int v2

main:
    movn 6, r4
    store r4, [v1]
    load [v1], r4
    movn 2, r5
    times r4, r5, r1
    load [v1], r4
    sub r1, r4, r5
    store r5, [v2]
    neg r1, r3
    movn 4, r4
    add r3, r4, r5
    store r5, [v1]
    halt
