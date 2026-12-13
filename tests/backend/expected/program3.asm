.target cminus-reg-v1

.int v1

main:
    movn 6, r4
    store r4, [v1]
    readb r1
    writeb r1
    movn 4, r4
    mload r4, r2
    load [v1], r4
    add r2, r4, r3
    movn 4, r4
    mstore r3, r4
    printi r3
    movn 1, r4
    printb r4
    halt
