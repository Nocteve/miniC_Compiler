# 未执行分支中的除零不是错误：v1 保持 0，正常 halt
.target cminus-reg-v1

.int v1

main:
    movn 0, r1
    cjmp r1, L1, L2
L1:
    movn 1, r2
    movn 0, r3
    div r2, r3, r4
    store r4, [v1]
L2:
    halt
