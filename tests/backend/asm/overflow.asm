# int32 加法溢出：2147483647 + 1
.target cminus-reg-v1

.int v1

main:
    movn 2147483647, r1
    movn 1, r2
    add r1, r2, r3
    store r3, [v1]
    halt
