# 读取未初始化寄存器：目标代码错误
.target cminus-reg-v1

.int v1

main:
    add r9, r1, r2
    halt
