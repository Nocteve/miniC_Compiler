# 除零运行时错误（未执行分支中的除零见 unexecuted_div.asm）
.target cminus-reg-v1

.int v1

main:
    movn 9, r1
    store r1, [v1]
    movn 1, r2
    movn 0, r3
    div r2, r3, r4
    halt
