# 算术与数据传送：规格书 3.1 示例，v1 = 3 + 4 = 7
.target cminus-reg-v1

.int v1
.int v2

main:
    movn 3, r1
    store r1, [v1]
    movn 4, r2
    store r2, [v2]
    load [v1], r3
    load [v2], r4
    add r3, r4, r5
    store r5, [v1]
    halt
