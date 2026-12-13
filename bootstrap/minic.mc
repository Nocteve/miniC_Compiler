/*
 * minic.mc —— 用 MiniC 编写的 MiniC 编译器（单文件自举编译器）。
 *
 * 总体算法（与 compiler/src 下 C 版 minicc 一致的四阶段）：
 *   1. 词法：read_byte() 从 stdin 逐字节读入源码存入线性内存，扫描为
 *      Token 数组（kind/value/start/len 四字段定长记录）。
 *   2. 语法+语义：无递归的迭代式递归下降。语句用“帧栈”消递归（BLOCK/IF/
 *      WHILE 三种帧），表达式用算符优先（shunting-yard：操作数栈+算符栈）
 *      消递归；同一遍完成作用域/符号表管理（初始化先于声明，内层遮蔽）
 *      与 int/bool 严格类型检查。
 *   3. 代码生成：AST 经显式任务栈（TASK 栈）做迭代后序遍历，表达式结果
 *      依次放入全新虚拟寄存器（单调编号、写后读，天然满足 VM 初始化检查）；
 *      && / || 用 cjmp 生成短路代码；if/while 用 L 标号；变量一符一号 vN。
 *   4. 输出：write_byte() 逐字节写出 cminus-reg-v1 文本汇编，程序末尾 halt。
 *
 * 内存布局（VM 线性 i32 内存，按字寻址）：
 *   0..99        控制单元（src_len/tok_cnt/node_cnt/各栈顶指针等）
 *   100          源字节区 SRC（400000 字，一字节一字）
 *   400100       Token 区（30000 条 x 4 字：kind,value,start,len）
 *   520100       AST 节点区（60000 个 x 8 字：kind,a,b,c,d,type,sym,next）
 *   1000100       语句帧栈 CTX（1024 帧 x 16 字）
 *   1016484       符号区 SYM（20000 条 x 6 字：name_start,name_len,slot,type,scope,next）
 *   1136484       作用区 SCOPE（4096 个 x 4 字：sym_head,parent）
 *   1152868       代码生成任务栈 TASK（30000 x 4 字）
 *   1272868       表达式结果寄存器栈 RESULT（20000 字）
 *   1292868       临时链收集区 TMP（10000 字）
 *   1302868      数字转字符串缓冲 DGT（16 字）
 *   1302900      一元运算符暂存 USTK（64 字）
 *   1303000      表达式操作数栈 OPND（20000 字）
 *   1323000      表达式算符栈 OPER（20000 字）
 *   1344000      关键字文本 KW（100 字）
 *   1344100      输出文本片段 TXT（152 字，见各 emit 处的注释）
 *
 * Token 编码：0 EOF  1 IDENT  2 INTLIT  3 int  4 bool  5 true  6 false
 *   7 if  8 else  9 while  10 +  11 -  12 *  13 /  14 <  15 >  16 <=  17 >=
 *   18 ==  19 !=  20 &&  21 ||  22 !  23 =  24 {  25 }  26 (  27 )  28 ;
 *   29 read_byte  30 write_byte  31 load  32 store  33 printi  34 printb  35 ,
 *
 * AST 节点 kind：1 BLOCK(a=语句链头) 2 DECL(a=init,b=type,sym) 3 ASSIGN(a=expr,sym)
 *   4 IF(a=cond,b=then,c=else) 5 WHILE(a=cond,b=body) 6 EMPTY 7 INTLIT(a=value)
 *   8 BOOLLIT(a=0/1) 9 IDENTREF(sym) 10 BINARY(a=算符编码,b=lhs,c=rhs,type)
 *   11 UNARY(a=1正2负3非,b=operand,type) 13 IOSTMT(a=expr,b=30/33/34)
 *   14 STORESTMT(a=addr,b=value) 15 READEXPR 16 MLOADEXPR(a=addr,type=int)
 *   语句链用节点第 8 字（+7）作 next 指针。
 *
 * 代码生成任务 TASK：1 STMT(f1=node) 2 LABEL(f1=标号) 3 JMP 4 CJMP(f1,t f2,f)
 *   5 EVAL(f1=expr node) 6 EPOST(f1=node) 7 MOVPOP(f1=dest) 8 MOVN(f1=reg,f2=值)
 *   9 STORE(f1=sym) 10 WRITEB 11 PRINTI 12 PRINTB 13 MSTORE 14 PUSHREG(f1=reg)。
 *   任务栈逆序压入、顺序弹出，即得正确的指令发射顺序。
 */
int main()
{
    /* ================= 全局状态 ================= */
    int src_len;    /* 源字节数 */
    int tok_cnt;    /* token 数 */
    int node_cnt;   /* AST 节点数 */
    int lbl_nxt;    /* 下一个 L 标号（从 1 起） */
    int scope_nxt;  /* 下一个作用域编号（1 为 main 最外层） */
    int sym_nxt;    /* 下一个符号编号（即 v 槽位号，从 1 起） */
    int cur_scope;  /* 当前作用域 */
    int cur_tok;    /* 当前 token 下标 */
    int reg_nxt;    /* 下一个虚拟寄存器号（从 1 起，单调递增不复用） */
    int ctx_top;    /* 语句帧栈顶 */
    int task_top;   /* 任务栈顶 */
    int res_top;    /* 结果寄存器栈顶 */
    int tmp_top;    /* TMP 收集区顶 */
    int opnd_top;   /* 表达式操作数栈顶 */
    int oper_top;   /* 表达式算符栈顶 */
    int ustk;       /* 一元运算符暂存个数 */
    int after;      /* 表达式完成后的动作码 */
    int expr_root;  /* 刚解析出的表达式根节点 */
    int mode;       /* 0 语句模式 1 表达式模式 */
    int is_st;      /* 语句模式子状态：0 普通 1 声明待名字 2 声明待分号 */
    int pend_type;  /* 待定声明类型 1 int 2 bool */
    int pend_ns;    /* 待定名字在源中的偏移 */
    int pend_nl;    /* 待定名字长度 */
    int pend_node;  /* 待定节点（store 的地址表达式等） */
    int pend_sym;   /* 待定符号 */
    int pend_kind;  /* 待定 IO 语句种类 */
    int item;       /* 待挂接的已完成语句节点 */
    int prog_blk;   /* 程序块节点 */
    int pos;        /* 词法扫描位置 */
    int cc;         /* 当前字符 */
    int c2;         /* 前瞻字符 */
    int kd;         /* 词法：token 种类 */
    int vl;         /* 词法：token 值 */
    int st2;        /* 词法：token 起始偏移 */
    int ln;         /* 词法：token 长度 */
    int dg;         /* 数字字符 */
    int v;          /* 数字累计值 */
    int i2;         /* 循环下标 */
    int s2;         /* 符号遍历游标 */
    int s2ns;       /* 符号名字偏移 */
    int s2nl;       /* 符号名字长度 */
    int sc;         /* 作用域遍历游标 */
    int g;          /* 查找到的符号编号 */
    int erty;       /* 表达式结果类型 */
    int ut;         /* 一元运算结果类型 */
    int ty;         /* 类型暂存 */
    int nd;         /* 新节点编号 */
    int nb;         /* 节点基地址 */
    int fb;         /* 帧基地址 */
    int ft;         /* 帧类型 */
    int blk;        /* 块节点 */
    int tail;       /* 语句链尾 */
    int ifn;        /* if 节点 */
    int stt;        /* if 帧状态 */
    int wn;         /* while 节点 */
    int sc2;        /* 新作用域编号 */
    int chn;        /* 语句链游标 */
    int h;          /* 链收集游标 */
    int s;          /* 符号序号游标 */
    int tb;         /* 任务基地址 */
    int tt;         /* 任务类型 */
    int f1;         /* 任务参数 1 */
    int f2;         /* 任务参数 2 */
    int r;          /* 寄存器号 */
    int rs;         /* 源寄存器 */
    int rr;         /* 右操作数寄存器 */
    int rl;         /* 左操作数寄存器 */
    int ra;         /* 地址寄存器 */
    int rv;         /* 值寄存器 */
    int rc;         /* 条件寄存器 */
    int rd;         /* 目的寄存器 */
    int l1;         /* 标号 */
    int l2;         /* 标号 */
    int l3;         /* 标号 */
    int op;         /* 算符 */
    int u;          /* 一元算符 */
    int b1;         /* 左操作数节点 */
    int b2;         /* 右操作数节点 */
    int lt2;        /* 左操作数类型 */
    int rt2;        /* 右操作数类型 */
    int resty;      /* 运算结果类型 */
    int p;          /* 优先级 */
    int tp;         /* 栈顶算符优先级 */
    int topk;       /* 栈顶算符 */
    int n;          /* 节点游标 */
    int frag_off;   /* 输出片段地址 */
    int frag_len;   /* 输出片段长度 */
    int w;          /* 写出游标地址 */
    int wl;         /* 写出长度 */
    int d;          /* 数字位数 */
    int n2;         /* 数字输出暂存 */
    int tk;         /* 当前 token 种类 */
    int ns;         /* token 名字偏移 */
    int nl;         /* token 名字长度 */
    int u2;         /* 暂存 */
    int e2;         /* 暂存 */
    int p1;         /* 前瞻 */
    bool ok;        /* 无错误标志 */
    bool done;      /* 语法分析完成 */
    bool expr_done; /* 表达式解析完成 */
    bool expect_opnd; /* 表达式：期待操作数 */
    bool red;       /* 表达式：继续归约 */
    bool cascading; /* 语句挂接继续 */
    bool dup;       /* 同域重复声明 */
    bool sep_found; /* 表达式栈内存在分组分隔符 */
    bool fnd;       /* 注释结束找到 */
    bool eq2;       /* 文本相等 */

    /* ================= 输出文本片段区初始化 ================= */
    /* 片段基址 1344100：".target cminus-reg-v1\n"（代码生成时另补一个空行） */
    store(1344100, 46); store(1344101, 116); store(1344102, 97); store(1344103, 114);
    store(1344104, 103); store(1344105, 101); store(1344106, 116); store(1344107, 32);
    store(1344108, 99); store(1344109, 109); store(1344110, 105); store(1344111, 110);
    store(1344112, 117); store(1344113, 115); store(1344114, 45); store(1344115, 114);
    store(1344116, 101); store(1344117, 103); store(1344118, 45); store(1344119, 118);
    store(1344120, 49); store(1344121, 10);
    /* 1344122 ".int v" */
    store(1344122, 46); store(1344123, 105); store(1344124, 110); store(1344125, 116);
    store(1344126, 32); store(1344127, 118);
    /* 1344128 "\n" */
    store(1344128, 10);
    /* 1344129 "main:\n" */
    store(1344129, 109); store(1344130, 97); store(1344131, 105); store(1344132, 110);
    store(1344133, 58); store(1344134, 10);
    /* 1344135 "    "（4 空格缩进） */
    store(1344135, 32); store(1344136, 32); store(1344137, 32); store(1344138, 32);
    /* 1344139 "movn" */
    store(1344139, 109); store(1344140, 111); store(1344141, 118); store(1344142, 110);
    /* 1344143 "mov" */
    store(1344143, 109); store(1344144, 111); store(1344145, 118);
    /* 1344146 "load" */
    store(1344146, 108); store(1344147, 111); store(1344148, 97); store(1344149, 100);
    /* 1344150 "store" */
    store(1344150, 115); store(1344151, 116); store(1344152, 111); store(1344153, 114);
    store(1344154, 101);
    /* 1344155 "add" */
    store(1344155, 97); store(1344156, 100); store(1344157, 100);
    /* 1344158 "sub" */
    store(1344158, 115); store(1344159, 117); store(1344160, 98);
    /* 1344161 "times" */
    store(1344161, 116); store(1344162, 105); store(1344163, 109); store(1344164, 101);
    store(1344165, 115);
    /* 1344166 "div" */
    store(1344166, 100); store(1344167, 105); store(1344168, 118);
    /* 1344169 "neg" */
    store(1344169, 110); store(1344170, 101); store(1344171, 103);
    /* 1344172 "not" */
    store(1344172, 110); store(1344173, 111); store(1344174, 116);
    /* 1344175 "lt" 1344177 "gt" 1344179 "le" 1344181 "ge" 1344183 "eq" 1344185 "ne" */
    store(1344175, 108); store(1344176, 116); store(1344177, 103); store(1344178, 116);
    store(1344179, 108); store(1344180, 101); store(1344181, 103); store(1344182, 101);
    store(1344183, 101); store(1344184, 113); store(1344185, 110); store(1344186, 101);
    /* 1344187 "jmp" */
    store(1344187, 106); store(1344188, 109); store(1344189, 112);
    /* 1344190 "cjmp" */
    store(1344190, 99); store(1344191, 106); store(1344192, 109); store(1344193, 112);
    /* 1344194 "readb" */
    store(1344194, 114); store(1344195, 101); store(1344196, 97); store(1344197, 100);
    store(1344198, 98);
    /* 1344199 "writeb" */
    store(1344199, 119); store(1344200, 114); store(1344201, 105); store(1344202, 116);
    store(1344203, 101); store(1344204, 98);
    /* 1344205 "mload" */
    store(1344205, 109); store(1344206, 108); store(1344207, 111); store(1344208, 97);
    store(1344209, 100);
    /* 1344210 "mstore" */
    store(1344210, 109); store(1344211, 115); store(1344212, 116); store(1344213, 111);
    store(1344214, 114); store(1344215, 101);
    /* 1344216 "printi" */
    store(1344216, 112); store(1344217, 114); store(1344218, 105); store(1344219, 110);
    store(1344220, 116); store(1344221, 105);
    /* 1344222 "printb" */
    store(1344222, 112); store(1344223, 114); store(1344224, 105); store(1344225, 110);
    store(1344226, 116); store(1344227, 98);
    /* 1344228 "halt" */
    store(1344228, 104); store(1344229, 97); store(1344230, 108); store(1344231, 116);
    /* 1344232 " r" 1344234 ", r" 1344237 " [v" 1344240 "]" */
    store(1344232, 32); store(1344233, 114); store(1344234, 44); store(1344235, 32);
    store(1344236, 114); store(1344237, 32); store(1344238, 91); store(1344239, 118);
    store(1344240, 93);
    /* 1344241 ", L" 1344244 " L" 1344246 ":" 1344247 " " 1344248 ", [v" 1344252 "L" */
    store(1344241, 44); store(1344242, 32); store(1344243, 76); store(1344244, 32);
    store(1344245, 76); store(1344246, 58); store(1344247, 32); store(1344248, 44);
    store(1344249, 32); store(1344250, 91); store(1344251, 118); store(1344252, 76);

    /* ================= 关键字文本区初始化（基址 1344000） ================= */
    store(1344000, 105); store(1344001, 110); store(1344002, 116);       /* "int" */
    store(1344003, 98); store(1344004, 111); store(1344005, 111);
    store(1344006, 108);                                                 /* "bool" */
    store(1344007, 116); store(1344008, 114); store(1344009, 117);
    store(1344010, 101);                                                 /* "true" */
    store(1344011, 102); store(1344012, 97); store(1344013, 108);
    store(1344014, 115); store(1344015, 101);                            /* "false" */
    store(1344016, 105); store(1344017, 102);                            /* "if" */
    store(1344018, 101); store(1344019, 108); store(1344020, 115);
    store(1344021, 101);                                                 /* "else" */
    store(1344022, 119); store(1344023, 104); store(1344024, 105);
    store(1344025, 108); store(1344026, 101);                            /* "while" */
    store(1344027, 114); store(1344028, 101); store(1344029, 97);
    store(1344030, 100); store(1344031, 95); store(1344032, 98);
    store(1344033, 121); store(1344034, 116); store(1344035, 101);       /* "read_byte" */
    store(1344036, 119); store(1344037, 114); store(1344038, 105);
    store(1344039, 116); store(1344040, 101); store(1344041, 95);
    store(1344042, 98); store(1344043, 121); store(1344044, 116);
    store(1344045, 101);                                                 /* "write_byte" */
    store(1344046, 108); store(1344047, 111); store(1344048, 97);
    store(1344049, 100);                                                 /* "load" */
    store(1344050, 115); store(1344051, 116); store(1344052, 111);
    store(1344053, 114); store(1344054, 101);                            /* "store" */
    store(1344055, 112); store(1344056, 114); store(1344057, 105);
    store(1344058, 110); store(1344059, 116); store(1344060, 105);       /* "printi" */
    store(1344061, 112); store(1344062, 114); store(1344063, 105);
    store(1344064, 110); store(1344065, 116); store(1344066, 98);        /* "printb" */
    store(1344067, 109); store(1344068, 97); store(1344069, 105);
    store(1344070, 110);                                                 /* "main" */

    /* ================= 计数器与栈初始化 ================= */
    src_len = 0; tok_cnt = 0; node_cnt = 0; lbl_nxt = 1; scope_nxt = 2;
    sym_nxt = 1; cur_scope = 1; cur_tok = 0; reg_nxt = 1;
    ctx_top = 0; task_top = 0; res_top = 0; tmp_top = 0;
    ok = true; done = false; mode = 0; is_st = 0; pend_node = 0;
    store(0, 0);        /* 0 号单元占位（符号/节点编号从 1 起） */

    /* 根作用域 1：父作用域为 0 */
    store(1136484, 0);   /* scope 1 sym_head */
    store(836485, 0);   /* scope 1 parent */

    /* ================= 阶段 1：read_byte 读入全部源码 ================= */
    v = read_byte();
    while (v != -1 && ok == true) {
        if (src_len >= 400000) { ok = false; }
        else { store(100 + src_len, v); src_len = src_len + 1; }
        v = read_byte();
    }

    /* ================= 阶段 2：词法分析 =================
     * 扫描 SRC[0..src_len)，产出 Token 数组。
     * kd = -1 表示本字符不产出 token（空白/注释）。 */
    pos = 0;
    while (pos < src_len && ok == true) {
        cc = load(100 + pos);
        kd = -1; vl = 0; st2 = pos; ln = 1;
        if (cc == 32 || cc == 9 || cc == 13 || cc == 10) {
            pos = pos + 1;
        } else if (cc == 47) {
            /* '/'：注释或除号 */
            c2 = 0;
            if (pos + 1 < src_len) { c2 = load(100 + pos + 1); }
            if (c2 == 47) {
                pos = pos + 2;
                while (pos < src_len && load(100 + pos) != 10) { pos = pos + 1; }
            } else if (c2 == 42) {
                fnd = false;
                pos = pos + 2;
                while (pos + 1 < src_len && fnd == false) {
                    if (load(100 + pos) == 42 && load(100 + pos + 1) == 47) { fnd = true; }
                    else { pos = pos + 1; }
                }
                if (fnd == true) { pos = pos + 2; }
                else { ok = false; }
            } else {
                kd = 13; pos = pos + 1; ln = 1;
            }
        } else if (cc >= 48 && cc <= 57) {
            /* 整数字面量 */
            kd = 2; st2 = pos; v = 0;
            while (pos < src_len && cc >= 48 && cc <= 57) {
                dg = cc - 48;
                if (v > 214748364 || (v == 214748364 && dg > 7)) { ok = false; }
                else { v = v * 10 + dg; }
                pos = pos + 1;
                if (pos < src_len) { cc = load(100 + pos); }
                else { cc = 0; }
            }
            vl = v; ln = pos - st2;
        } else if ((cc >= 65 && cc <= 90) || (cc >= 97 && cc <= 122) || cc == 95) {
            /* 标识符或关键字 */
            kd = 1; st2 = pos;
            fnd = false;
            while (fnd == false) {
                cc = load(100 + pos);
                if ((cc >= 65 && cc <= 90) || (cc >= 97 && cc <= 122)
                    || (cc >= 48 && cc <= 57) || cc == 95) { pos = pos + 1; }
                else { fnd = true; }
                if (pos >= src_len) { fnd = true; }
            }
            ln = pos - st2;
            /* 关键字匹配：长度相同且逐字节相等 */
            eq2 = true;
            if (ln != 3) { eq2 = false; }
            i2 = 0;
            while (i2 < 3) {
                if (load(100 + st2 + i2) != load(1344000 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 3; }
            eq2 = true;
            if (ln != 4) { eq2 = false; }
            i2 = 0;
            while (i2 < 4) {
                if (load(100 + st2 + i2) != load(1344003 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 4; }
            eq2 = true;
            if (ln != 4) { eq2 = false; }
            i2 = 0;
            while (i2 < 4) {
                if (load(100 + st2 + i2) != load(1344007 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 5; }
            eq2 = true;
            if (ln != 5) { eq2 = false; }
            i2 = 0;
            while (i2 < 5) {
                if (load(100 + st2 + i2) != load(1344011 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 6; }
            eq2 = true;
            if (ln != 2) { eq2 = false; }
            i2 = 0;
            while (i2 < 2) {
                if (load(100 + st2 + i2) != load(1344016 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 7; }
            eq2 = true;
            if (ln != 4) { eq2 = false; }
            i2 = 0;
            while (i2 < 4) {
                if (load(100 + st2 + i2) != load(1344018 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 8; }
            eq2 = true;
            if (ln != 5) { eq2 = false; }
            i2 = 0;
            while (i2 < 5) {
                if (load(100 + st2 + i2) != load(1344022 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 9; }
            eq2 = true;
            if (ln != 9) { eq2 = false; }
            i2 = 0;
            while (i2 < 9) {
                if (load(100 + st2 + i2) != load(1344027 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 29; }
            eq2 = true;
            if (ln != 10) { eq2 = false; }
            i2 = 0;
            while (i2 < 10) {
                if (load(100 + st2 + i2) != load(1344036 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 30; }
            eq2 = true;
            if (ln != 4) { eq2 = false; }
            i2 = 0;
            while (i2 < 4) {
                if (load(100 + st2 + i2) != load(1344046 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 31; }
            eq2 = true;
            if (ln != 5) { eq2 = false; }
            i2 = 0;
            while (i2 < 5) {
                if (load(100 + st2 + i2) != load(1344050 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 32; }
            eq2 = true;
            if (ln != 6) { eq2 = false; }
            i2 = 0;
            while (i2 < 6) {
                if (load(100 + st2 + i2) != load(1344055 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 33; }
            eq2 = true;
            if (ln != 6) { eq2 = false; }
            i2 = 0;
            while (i2 < 6) {
                if (load(100 + st2 + i2) != load(1344061 + i2)) { eq2 = false; }
                i2 = i2 + 1;
            }
            if (eq2 == true) { kd = 34; }
        } else {
            /* 运算符与界符：最长匹配 */
            c2 = 0;
            if (pos + 1 < src_len) { c2 = load(100 + pos + 1); }
            if (cc == 43) { kd = 10; pos = pos + 1; }
            else if (cc == 45) { kd = 11; pos = pos + 1; }
            else if (cc == 42) { kd = 12; pos = pos + 1; }
            else if (cc == 40) { kd = 26; pos = pos + 1; }
            else if (cc == 41) { kd = 27; pos = pos + 1; }
            else if (cc == 123) { kd = 24; pos = pos + 1; }
            else if (cc == 125) { kd = 25; pos = pos + 1; }
            else if (cc == 59) { kd = 28; pos = pos + 1; }
            else if (cc == 44) { kd = 35; pos = pos + 1; }
            else if (cc == 60) {
                if (c2 == 61) { kd = 16; pos = pos + 2; } else { kd = 14; pos = pos + 1; }
            } else if (cc == 62) {
                if (c2 == 61) { kd = 17; pos = pos + 2; } else { kd = 15; pos = pos + 1; }
            } else if (cc == 61) {
                if (c2 == 61) { kd = 18; pos = pos + 2; } else { kd = 23; pos = pos + 1; }
            } else if (cc == 33) {
                if (c2 == 61) { kd = 19; pos = pos + 2; } else { kd = 22; pos = pos + 1; }
            } else if (cc == 38) {
                if (c2 == 38) { kd = 20; pos = pos + 2; } else { ok = false; }
            } else if (cc == 124) {
                if (c2 == 124) { kd = 21; pos = pos + 2; } else { ok = false; }
            } else { ok = false; }
        }
        if (kd >= 0 && ok == true) {
            if (tok_cnt >= 30000) { ok = false; }
            else {
                store(400100 + tok_cnt * 4, kd);
                store(400100 + tok_cnt * 4 + 1, vl);
                store(400100 + tok_cnt * 4 + 2, st2);
                store(400100 + tok_cnt * 4 + 3, ln);
                tok_cnt = tok_cnt + 1;
            }
        }
    }
    /* EOF token */
    if (ok == true) {
        store(400100 + tok_cnt * 4, 0);
        store(400100 + tok_cnt * 4 + 1, 0);
        store(400100 + tok_cnt * 4 + 2, pos);
        store(400100 + tok_cnt * 4 + 3, 0);
        tok_cnt = tok_cnt + 1;
    }

    /* ================= 阶段 3：语法分析 + 语义检查 =================
     * 程序头：int main ( ) {。任何不符即 ok=false（静默失败，不产生输出）。 */
    if (load(400100 + cur_tok * 4) != 3) { ok = false; }
    if (ok == true) { cur_tok = cur_tok + 1; }
    if (ok == true) {
        if (load(400100 + cur_tok * 4) != 1) { ok = false; }
    }
    if (ok == true) {
        /* 入口必须命名为 main */
        ln = load(400100 + cur_tok * 4 + 3);
        eq2 = true;
        if (ln != 4) { eq2 = false; }
        i2 = 0;
        while (i2 < 4) {
            if (load(100 + load(400100 + cur_tok * 4 + 2) + i2) != load(1344067 + i2)) { eq2 = false; }
            i2 = i2 + 1;
        }
        if (eq2 == false) { ok = false; }
        cur_tok = cur_tok + 1;
    }
    if (ok == true) {
        if (load(400100 + cur_tok * 4) != 26) { ok = false; }
        else { cur_tok = cur_tok + 1; }
    }
    if (ok == true) {
        if (load(400100 + cur_tok * 4) != 27) { ok = false; }
        else { cur_tok = cur_tok + 1; }
    }
    /* '{'：建立程序块节点、根作用域已在 1 号、压入 BLOCK 帧 */
    if (ok == true) {
        if (load(400100 + cur_tok * 4) != 24) { ok = false; }
        else { cur_tok = cur_tok + 1; }
    }
    if (ok == true) {
        nd = node_cnt + 1; node_cnt = nd;
        nb = 520100 + (nd - 1) * 8;
        store(nb, 1); store(nb + 1, 0); store(nb + 2, 0); store(nb + 3, 0);
        store(nb + 4, 0); store(nb + 5, 0); store(nb + 6, 0); store(nb + 7, 0);
        ctx_top = ctx_top + 1;
        fb = 1000100 + (ctx_top - 1) * 16;
        store(fb, 1);       /* BLOCK 帧 */
        store(fb + 1, nd);  /* 块节点 */
        store(fb + 2, 0);   /* 链尾 */
        store(fb + 3, 0);
        store(fb + 4, cur_scope); /* 恢复用（根作用域的父为 0） */
    }

    /* -------- 主循环：语句模式 / 表达式模式 -------- */
    while (ok == true && done == false) {
        if (mode == 1) {
            /*（表达式模式在下一节实现）*/
            expr_done = false;
            while (expr_done == false && ok == true) {
                tk = load(400100 + cur_tok * 4);
                if (expect_opnd == true) {
                    if (tk == 2) {
                        /* 整数字面量 */
                        vl = load(400100 + cur_tok * 4 + 1);
                        cur_tok = cur_tok + 1;
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 7); store(nb + 1, vl); store(nb + 2, 0);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 1);
                        store(nb + 6, 0); store(nb + 7, 0);
                        store(1303000 + opnd_top, nd);
                        opnd_top = opnd_top + 1;
                        expect_opnd = false;
                    } else if (tk == 5 || tk == 6) {
                        /* 布尔字面量 */
                        vl = 0;
                        if (tk == 5) { vl = 1; }
                        cur_tok = cur_tok + 1;
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 8); store(nb + 1, vl); store(nb + 2, 0);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 2);
                        store(nb + 6, 0); store(nb + 7, 0);
                        store(1303000 + opnd_top, nd);
                        opnd_top = opnd_top + 1;
                        expect_opnd = false;
                    } else if (tk == 1) {
                        /* 变量引用：逐层向外查找符号 */
                        ns = load(400100 + cur_tok * 4 + 2);
                        nl = load(400100 + cur_tok * 4 + 3);
                        g = 0;
                        sc = cur_scope;
                        while (sc != 0 && g == 0) {
                            s2 = load(1136484 + (sc - 1) * 4);
                            while (s2 != 0 && g == 0) {
                                s2ns = load(1016484 + (s2 - 1) * 6);
                                s2nl = load(1016484 + (s2 - 1) * 6 + 1);
                                eq2 = true;
                                if (s2nl != nl) { eq2 = false; }
                                i2 = 0;
                                while (i2 < s2nl) {
                                    if (load(100 + s2ns + i2) != load(100 + ns + i2)) { eq2 = false; }
                                    i2 = i2 + 1;
                                }
                                if (eq2 == true) { g = s2; }
                                s2 = load(1016484 + (s2 - 1) * 6 + 5);
                            }
                            sc = load(1136484 + (sc - 1) * 4 + 1);
                        }
                        if (g == 0) { ok = false; }
                        if (ok == true) {
                            ty = load(1016484 + (g - 1) * 6 + 3);
                            cur_tok = cur_tok + 1;
                            nd = node_cnt + 1; node_cnt = nd;
                            nb = 520100 + (nd - 1) * 8;
                            store(nb, 9); store(nb + 1, 0); store(nb + 2, 0);
                            store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, ty);
                            store(nb + 6, g); store(nb + 7, 0);
                            store(1303000 + opnd_top, nd);
                            opnd_top = opnd_top + 1;
                            expect_opnd = false;
                        }
                    } else if (tk == 29) {
                        /* read_byte() */
                        cur_tok = cur_tok + 1;
                        if (load(400100 + cur_tok * 4) != 26) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                        if (ok == true) {
                            if (load(400100 + cur_tok * 4) != 27) { ok = false; }
                            else { cur_tok = cur_tok + 1; }
                        }
                        if (ok == true) {
                            nd = node_cnt + 1; node_cnt = nd;
                            nb = 520100 + (nd - 1) * 8;
                            store(nb, 15); store(nb + 1, 0); store(nb + 2, 0);
                            store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 1);
                            store(nb + 6, 0); store(nb + 7, 0);
                            store(1303000 + opnd_top, nd);
                            opnd_top = opnd_top + 1;
                            expect_opnd = false;
                        }
                    } else if (tk == 31) {
                        /* load( ：压入 SEPLOAD 分隔符，子表达式在 ')' 处包装 */
                        cur_tok = cur_tok + 1;
                        if (load(400100 + cur_tok * 4) != 26) { ok = false; }
                        else {
                            cur_tok = cur_tok + 1;
                            store(1323000 + oper_top, 91);
                            oper_top = oper_top + 1;
                        }
                    } else if (tk == 10 || tk == 11 || tk == 22) {
                        /* 一元 + - !：暂存，操作数完成后反向包装（右结合） */
                        u2 = 1;
                        if (tk == 11) { u2 = 2; }
                        if (tk == 22) { u2 = 3; }
                        store(1302900 + ustk, u2);
                        ustk = ustk + 1;
                        cur_tok = cur_tok + 1;
                    } else if (tk == 26) {
                        /* '('：压入 SEP 分隔符 */
                        cur_tok = cur_tok + 1;
                        store(1323000 + oper_top, 90);
                        oper_top = oper_top + 1;
                    } else {
                        ok = false;
                    }
                    /* 操作数原子完成：包装暂存的一元运算符 */
                    if (ok == true && expect_opnd == false) {
                        while (ustk > 0 && ok == true) {
                            ustk = ustk - 1;
                            u = load(1302900 + ustk);
                            e2 = load(1303000 + (opnd_top - 1));
                            ut = 1;
                            if (u == 3) { ut = 2; }
                            ty = load(520100 + (e2 - 1) * 8 + 5);
                            if (u == 3) {
                                if (ty != 2) { ok = false; }
                            } else {
                                if (ty != 1) { ok = false; }
                            }
                            if (ok == true) {
                                nd = node_cnt + 1; node_cnt = nd;
                                nb = 520100 + (nd - 1) * 8;
                                store(nb, 11); store(nb + 1, u); store(nb + 2, e2);
                                store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, ut);
                                store(nb + 6, 0); store(nb + 7, 0);
                                store(1303000 + (opnd_top - 1), nd);
                            }
                        }
                    }
                } else {
                    /* 期待二元运算符或表达式结束 */
                    /* 先扫描算符栈是否含 '(' / load( 分隔符：
                     * 有则 ')' 关闭表达式内的分组，无则 ')' 是 if/while/
                     * store/load 语句的结束符，表达式到此为止。 */
                    sep_found = false;
                    p = 0;
                    while (p < oper_top) {
                        u2 = load(1323000 + p);
                        if (u2 >= 90) { sep_found = true; }
                        p = p + 1;
                    }
                    if (tk >= 10 && tk <= 21) {
                        /* 优先级：乘除30 加减20 关系15 相等10 与5 或3 */
                        if (tk == 12 || tk == 13) { p = 30; }
                        else if (tk == 10 || tk == 11) { p = 20; }
                        else if (tk >= 14 && tk <= 17) { p = 15; }
                        else if (tk >= 18 && tk <= 19) { p = 10; }
                        else if (tk == 20) { p = 5; }
                        else { p = 3; }
                        red = true;
                        while (red == true && ok == true) {
                            if (oper_top == 0) { red = false; }
                            else {
                                topk = load(1323000 + (oper_top - 1));
                                if (topk >= 90) { red = false; }
                                else {
                                    if (topk == 12 || topk == 13) { tp = 30; }
                                    else if (topk == 10 || topk == 11) { tp = 20; }
                                    else if (topk >= 14 && topk <= 17) { tp = 15; }
                                    else if (topk >= 18 && topk <= 19) { tp = 10; }
                                    else if (topk == 20) { tp = 5; }
                                    else { tp = 3; }
                                    if (tp < p) { red = false; }
                                    else {
                                        /* 归约：弹栈顶二元运算，建节点并检查类型 */
                                        oper_top = oper_top - 1;
                                        b2 = load(1303000 + (opnd_top - 1));
                                        opnd_top = opnd_top - 1;
                                        b1 = load(1303000 + (opnd_top - 1));
                                        opnd_top = opnd_top - 1;
                                        lt2 = load(520100 + (b1 - 1) * 8 + 5);
                                        rt2 = load(520100 + (b2 - 1) * 8 + 5);
                                        resty = 1;
                                        if (topk >= 10 && topk <= 13) {
                                            if (lt2 != 1 || rt2 != 1) { ok = false; }
                                        } else if (topk >= 14 && topk <= 17) {
                                            if (lt2 != 1 || rt2 != 1) { ok = false; }
                                            resty = 2;
                                        } else if (topk >= 18 && topk <= 19) {
                                            if (lt2 != rt2) { ok = false; }
                                            resty = 2;
                                        } else {
                                            if (lt2 != 2 || rt2 != 2) { ok = false; }
                                            resty = 2;
                                        }
                                        if (ok == true) {
                                            nd = node_cnt + 1; node_cnt = nd;
                                            nb = 520100 + (nd - 1) * 8;
                                            store(nb, 10); store(nb + 1, topk);
                                            store(nb + 2, b1); store(nb + 3, b2);
                                            store(nb + 4, 0); store(nb + 5, resty);
                                            store(nb + 6, 0); store(nb + 7, 0);
                                            store(1303000 + opnd_top, nd);
                                            opnd_top = opnd_top + 1;
                                        }
                                    }
                                }
                            }
                        }
                        if (ok == true) {
                            store(1323000 + oper_top, tk);
                            oper_top = oper_top + 1;
                            cur_tok = cur_tok + 1;
                            expect_opnd = true;
                        }
                    } else if (tk == 27 && sep_found == true) {
                        /* ')'：归约至分隔符；SEPLOAD 包装为 load 表达式 */
                        red = true;
                        while (red == true && ok == true) {
                            if (oper_top == 0) { ok = false; }
                            else {
                                topk = load(1323000 + (oper_top - 1));
                                if (topk == 90) {
                                    oper_top = oper_top - 1;
                                    red = false;
                                } else if (topk == 91) {
                                    oper_top = oper_top - 1;
                                    e2 = load(1303000 + (opnd_top - 1));
                                    opnd_top = opnd_top - 1;
                                    nd = node_cnt + 1; node_cnt = nd;
                                    nb = 520100 + (nd - 1) * 8;
                                    store(nb, 16); store(nb + 1, e2); store(nb + 2, 0);
                                    store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 1);
                                    store(nb + 6, 0); store(nb + 7, 0);
                                    store(1303000 + opnd_top, nd);
                                    opnd_top = opnd_top + 1;
                                    red = false;
                                } else {
                                    oper_top = oper_top - 1;
                                    b2 = load(1303000 + (opnd_top - 1));
                                    opnd_top = opnd_top - 1;
                                    b1 = load(1303000 + (opnd_top - 1));
                                    opnd_top = opnd_top - 1;
                                    lt2 = load(520100 + (b1 - 1) * 8 + 5);
                                    rt2 = load(520100 + (b2 - 1) * 8 + 5);
                                    resty = 1;
                                    if (topk >= 10 && topk <= 13) {
                                        if (lt2 != 1 || rt2 != 1) { ok = false; }
                                    } else if (topk >= 14 && topk <= 17) {
                                        if (lt2 != 1 || rt2 != 1) { ok = false; }
                                        resty = 2;
                                    } else if (topk >= 18 && topk <= 19) {
                                        if (lt2 != rt2) { ok = false; }
                                        resty = 2;
                                    } else {
                                        if (lt2 != 2 || rt2 != 2) { ok = false; }
                                        resty = 2;
                                    }
                                    if (ok == true) {
                                        nd = node_cnt + 1; node_cnt = nd;
                                        nb = 520100 + (nd - 1) * 8;
                                        store(nb, 10); store(nb + 1, topk);
                                        store(nb + 2, b1); store(nb + 3, b2);
                                        store(nb + 4, 0); store(nb + 5, resty);
                                        store(nb + 6, 0); store(nb + 7, 0);
                                        store(1303000 + opnd_top, nd);
                                        opnd_top = opnd_top + 1;
                                    }
                                }
                            }
                        }
                        if (ok == true) {
                            /* 括号 / load 组完成的原子：包装一元运算符 */
                            while (ustk > 0 && ok == true) {
                                ustk = ustk - 1;
                                u = load(1302900 + ustk);
                                e2 = load(1303000 + (opnd_top - 1));
                                ut = 1;
                                if (u == 3) { ut = 2; }
                                ty = load(520100 + (e2 - 1) * 8 + 5);
                                if (u == 3) {
                                    if (ty != 2) { ok = false; }
                                } else {
                                    if (ty != 1) { ok = false; }
                                }
                                if (ok == true) {
                                    nd = node_cnt + 1; node_cnt = nd;
                                    nb = 520100 + (nd - 1) * 8;
                                    store(nb, 11); store(nb + 1, u); store(nb + 2, e2);
                                    store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, ut);
                                    store(nb + 6, 0); store(nb + 7, 0);
                                    store(1303000 + (opnd_top - 1), nd);
                                }
                            }
                            cur_tok = cur_tok + 1;
                            expect_opnd = false;
                        }
                    } else {
                        /* 表达式结束：包装一元、清空算符栈、取根 */
                        while (ustk > 0 && ok == true) {
                            ustk = ustk - 1;
                            u = load(1302900 + ustk);
                            e2 = load(1303000 + (opnd_top - 1));
                            ut = 1;
                            if (u == 3) { ut = 2; }
                            ty = load(520100 + (e2 - 1) * 8 + 5);
                            if (u == 3) {
                                if (ty != 2) { ok = false; }
                            } else {
                                if (ty != 1) { ok = false; }
                            }
                            if (ok == true) {
                                nd = node_cnt + 1; node_cnt = nd;
                                nb = 520100 + (nd - 1) * 8;
                                store(nb, 11); store(nb + 1, u); store(nb + 2, e2);
                                store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, ut);
                                store(nb + 6, 0); store(nb + 7, 0);
                                store(1303000 + (opnd_top - 1), nd);
                            }
                        }
                        while (oper_top > 0 && ok == true) {
                            topk = load(1323000 + (oper_top - 1));
                            if (topk >= 90) { ok = false; }
                            else {
                                oper_top = oper_top - 1;
                                b2 = load(1303000 + (opnd_top - 1));
                                opnd_top = opnd_top - 1;
                                b1 = load(1303000 + (opnd_top - 1));
                                opnd_top = opnd_top - 1;
                                lt2 = load(520100 + (b1 - 1) * 8 + 5);
                                rt2 = load(520100 + (b2 - 1) * 8 + 5);
                                resty = 1;
                                if (topk >= 10 && topk <= 13) {
                                    if (lt2 != 1 || rt2 != 1) { ok = false; }
                                } else if (topk >= 14 && topk <= 17) {
                                    if (lt2 != 1 || rt2 != 1) { ok = false; }
                                    resty = 2;
                                } else if (topk >= 18 && topk <= 19) {
                                    if (lt2 != rt2) { ok = false; }
                                    resty = 2;
                                } else {
                                    if (lt2 != 2 || rt2 != 2) { ok = false; }
                                    resty = 2;
                                }
                                if (ok == true) {
                                    nd = node_cnt + 1; node_cnt = nd;
                                    nb = 520100 + (nd - 1) * 8;
                                    store(nb, 10); store(nb + 1, topk);
                                    store(nb + 2, b1); store(nb + 3, b2);
                                    store(nb + 4, 0); store(nb + 5, resty);
                                    store(nb + 6, 0); store(nb + 7, 0);
                                    store(1303000 + opnd_top, nd);
                                    opnd_top = opnd_top + 1;
                                }
                            }
                        }
                        if (opnd_top != 1) { ok = false; }
                        if (ok == true) {
                            expr_root = load(1303000);
                            opnd_top = 0;
                            expr_done = true;
                        }
                    }
                }
            }
            /* -------- 表达式完成后的动作 -------- */
            if (ok == true) {
                erty = load(520100 + (expr_root - 1) * 8 + 5);
                if (after == 1) {
                    /* 声明初始化：先查类型再登记符号（初始化表达式绑定外层同名） */
                    if (erty != pend_type) { ok = false; }
                    if (ok == true) {
                        dup = false;
                        s2 = load(1136484 + (cur_scope - 1) * 4);
                        while (s2 != 0 && dup == false) {
                            s2ns = load(1016484 + (s2 - 1) * 6);
                            s2nl = load(1016484 + (s2 - 1) * 6 + 1);
                            eq2 = true;
                            if (s2nl != pend_nl) { eq2 = false; }
                            i2 = 0;
                            while (i2 < s2nl) {
                                if (load(100 + s2ns + i2) != load(100 + pend_ns + i2)) { eq2 = false; }
                                i2 = i2 + 1;
                            }
                            if (eq2 == true) { dup = true; }
                            s2 = load(1016484 + (s2 - 1) * 6 + 5);
                        }
                        if (dup == true) { ok = false; }
                    }
                    if (ok == true) {
                        pend_sym = sym_nxt;
                        sym_nxt = sym_nxt + 1;
                        nb = 1016484 + (pend_sym - 1) * 6;
                        store(nb, pend_ns);
                        store(nb + 1, pend_nl);
                        store(nb + 2, pend_sym);
                        store(nb + 3, pend_type);
                        store(nb + 4, cur_scope);
                        store(nb + 5, load(1136484 + (cur_scope - 1) * 4));
                        store(1136484 + (cur_scope - 1) * 4, pend_sym);
                    }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 28) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 2); store(nb + 1, expr_root); store(nb + 2, pend_type);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 0);
                        store(nb + 6, pend_sym); store(nb + 7, 0);
                        item = nd;
                        is_st = 0;
                        mode = 0;
                    }
                } else if (after == 2) {
                    /* 赋值：与目标变量类型一致 */
                    ty = load(1016484 + (pend_sym - 1) * 6 + 3);
                    if (erty != ty) { ok = false; }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 28) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 3); store(nb + 1, expr_root); store(nb + 2, 0);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 0);
                        store(nb + 6, pend_sym); store(nb + 7, 0);
                        item = nd;
                        mode = 0;
                    }
                } else if (after == 3) {
                    /* if 条件：bool；建立 IF 帧等待受控语句 */
                    if (erty != 2) { ok = false; }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 27) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 4); store(nb + 1, expr_root); store(nb + 2, 0);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 0);
                        store(nb + 6, 0); store(nb + 7, 0);
                        ctx_top = ctx_top + 1;
                        fb = 1000100 + (ctx_top - 1) * 16;
                        store(fb, 2);
                        store(fb + 1, nd);
                        store(fb + 2, 0);
                        store(fb + 3, 0);
                        store(fb + 4, 0);
                        mode = 0;
                    }
                } else if (after == 4) {
                    /* while 条件：bool；建立 WHILE 帧 */
                    if (erty != 2) { ok = false; }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 27) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 5); store(nb + 1, expr_root); store(nb + 2, 0);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 0);
                        store(nb + 6, 0); store(nb + 7, 0);
                        ctx_top = ctx_top + 1;
                        fb = 1000100 + (ctx_top - 1) * 16;
                        store(fb, 3);
                        store(fb + 1, nd);
                        store(fb + 2, 0);
                        store(fb + 3, 0);
                        store(fb + 4, 0);
                        mode = 0;
                    }
                } else if (after == 5) {
                    /* IO 语句：write_byte/printi 要 int，printb 要 bool */
                    ty = 1;
                    if (pend_kind == 34) { ty = 2; }
                    if (erty != ty) { ok = false; }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 27) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 28) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 13); store(nb + 1, expr_root); store(nb + 2, pend_kind);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 0);
                        store(nb + 6, 0); store(nb + 7, 0);
                        item = nd;
                        mode = 0;
                    }
                } else if (after == 6) {
                    /* store( 的地址表达式：须 int，期待逗号后继续值表达式 */
                    if (erty != 1) { ok = false; }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 35) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        pend_node = expr_root;
                        after = 7;
                        opnd_top = 0;
                        oper_top = 0;
                        ustk = 0;
                        expect_opnd = true;
                        mode = 1;
                    }
                } else {
                    /* after == 7：store 的值表达式，须 int */
                    if (erty != 1) { ok = false; }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 27) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        if (load(400100 + cur_tok * 4) != 28) { ok = false; }
                        else { cur_tok = cur_tok + 1; }
                    }
                    if (ok == true) {
                        nd = node_cnt + 1; node_cnt = nd;
                        nb = 520100 + (nd - 1) * 8;
                        store(nb, 14); store(nb + 1, pend_node); store(nb + 2, expr_root);
                        store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 0);
                        store(nb + 6, 0); store(nb + 7, 0);
                        item = nd;
                        mode = 0;
                    }
                }
            }
        } else {
            /* ================= 语句模式 ================= */
            if (is_st == 1) {
                /* 声明待名字 */
                if (load(400100 + cur_tok * 4) != 1) { ok = false; }
                if (ok == true) {
                    pend_ns = load(400100 + cur_tok * 4 + 2);
                    pend_nl = load(400100 + cur_tok * 4 + 3);
                    cur_tok = cur_tok + 1;
                    if (load(400100 + cur_tok * 4) == 23) {
                        cur_tok = cur_tok + 1;
                        after = 1;
                        mode = 1;
                        opnd_top = 0;
                        oper_top = 0;
                        ustk = 0;
                        expect_opnd = true;
                    } else {
                        is_st = 2;
                    }
                }
            } else if (is_st == 2) {
                /* 声明无初始化：直接登记符号（默认 0/false）并建节点 */
                if (load(400100 + cur_tok * 4) != 28) { ok = false; }
                if (ok == true) { cur_tok = cur_tok + 1; }
                if (ok == true) {
                    dup = false;
                    s2 = load(1136484 + (cur_scope - 1) * 4);
                    while (s2 != 0 && dup == false) {
                        s2ns = load(1016484 + (s2 - 1) * 6);
                        s2nl = load(1016484 + (s2 - 1) * 6 + 1);
                        eq2 = true;
                        if (s2nl != pend_nl) { eq2 = false; }
                        i2 = 0;
                        while (i2 < s2nl) {
                            if (load(100 + s2ns + i2) != load(100 + pend_ns + i2)) { eq2 = false; }
                            i2 = i2 + 1;
                        }
                        if (eq2 == true) { dup = true; }
                        s2 = load(1016484 + (s2 - 1) * 6 + 5);
                    }
                    if (dup == true) { ok = false; }
                }
                if (ok == true) {
                    pend_sym = sym_nxt;
                    sym_nxt = sym_nxt + 1;
                    nb = 1016484 + (pend_sym - 1) * 6;
                    store(nb, pend_ns);
                    store(nb + 1, pend_nl);
                    store(nb + 2, pend_sym);
                    store(nb + 3, pend_type);
                    store(nb + 4, cur_scope);
                    store(nb + 5, load(1136484 + (cur_scope - 1) * 4));
                    store(1136484 + (cur_scope - 1) * 4, pend_sym);
                }
                if (ok == true) {
                    nd = node_cnt + 1; node_cnt = nd;
                    nb = 520100 + (nd - 1) * 8;
                    store(nb, 2); store(nb + 1, 0); store(nb + 2, pend_type);
                    store(nb + 3, 0); store(nb + 4, 0); store(nb + 5, 0);
                    store(nb + 6, pend_sym); store(nb + 7, 0);
                    item = nd;
                    is_st = 0;
                }
            } else {
                tk = load(400100 + cur_tok * 4);
                if (tk == 25) {
                    /* '}'：弹出 BLOCK 帧，恢复作用域；弹空即程序块结束 */
                    cur_tok = cur_tok + 1;
                    if (ctx_top == 0) { ok = false; }
                    if (ok == true) {
                        fb = 1000100 + (ctx_top - 1) * 16;
                        if (load(fb) != 1) { ok = false; }
                    }
                    if (ok == true) {
                        item = load(fb + 1);
                        cur_scope = load(fb + 4);
                        ctx_top = ctx_top - 1;
                        if (ctx_top == 0) {
                            prog_blk = item;
                            item = 0;
                            done = true;
                        }
                    }
                } else if (tk == 0) {
                    /* EOF 时程序必已结束，到达此处即结构不平衡 */
                    ok = false;
                } else if (tk == 24) {
                    /* '{'：新块 = 新节点 + 新作用域 + BLOCK 帧 */
                    cur_tok = cur_tok + 1;
                    nd = node_cnt + 1; node_cnt = nd;
                    nb = 520100 + (nd - 1) * 8;
                    store(nb, 1); store(nb + 1, 0); store(nb + 2, 0); store(nb + 3, 0);
                    store(nb + 4, 0); store(nb + 5, 0); store(nb + 6, 0); store(nb + 7, 0);
                    sc2 = scope_nxt;
                    scope_nxt = scope_nxt + 1;
                    store(1136484 + (sc2 - 1) * 4, 0);
                    store(1136484 + (sc2 - 1) * 4 + 1, cur_scope);
                    ctx_top = ctx_top + 1;
                    fb = 1000100 + (ctx_top - 1) * 16;
                    store(fb, 1);
                    store(fb + 1, nd);
                    store(fb + 2, 0);
                    store(fb + 3, 0);
                    store(fb + 4, cur_scope);
                    cur_scope = sc2;
                } else if (tk == 7) {
                    /* if ( */
                    cur_tok = cur_tok + 1;
                    if (load(400100 + cur_tok * 4) != 26) { ok = false; }
                    if (ok == true) {
                        cur_tok = cur_tok + 1;
                        after = 3;
                        mode = 1;
                        opnd_top = 0;
                        oper_top = 0;
                        ustk = 0;
                        expect_opnd = true;
                    }
                } else if (tk == 9) {
                    /* while ( */
                    cur_tok = cur_tok + 1;
                    if (load(400100 + cur_tok * 4) != 26) { ok = false; }
                    if (ok == true) {
                        cur_tok = cur_tok + 1;
                        after = 4;
                        mode = 1;
                        opnd_top = 0;
                        oper_top = 0;
                        ustk = 0;
                        expect_opnd = true;
                    }
                } else if (tk == 3 || tk == 4) {
                    /* 声明 */
                    pend_type = tk - 2;
                    cur_tok = cur_tok + 1;
                    is_st = 1;
                } else if (tk == 1) {
                    /* 赋值：查目标符号后进入表达式模式 */
                    pend_ns = load(400100 + cur_tok * 4 + 2);
                    pend_nl = load(400100 + cur_tok * 4 + 3);
                    cur_tok = cur_tok + 1;
                    if (load(400100 + cur_tok * 4) != 23) { ok = false; }
                    if (ok == true) {
                        cur_tok = cur_tok + 1;
                        g = 0;
                        sc = cur_scope;
                        while (sc != 0 && g == 0) {
                            s2 = load(1136484 + (sc - 1) * 4);
                            while (s2 != 0 && g == 0) {
                                s2ns = load(1016484 + (s2 - 1) * 6);
                                s2nl = load(1016484 + (s2 - 1) * 6 + 1);
                                eq2 = true;
                                if (s2nl != pend_nl) { eq2 = false; }
                                i2 = 0;
                                while (i2 < s2nl) {
                                    if (load(100 + s2ns + i2) != load(100 + pend_ns + i2)) { eq2 = false; }
                                    i2 = i2 + 1;
                                }
                                if (eq2 == true) { g = s2; }
                                s2 = load(1016484 + (s2 - 1) * 6 + 5);
                            }
                            sc = load(1136484 + (sc - 1) * 4 + 1);
                        }
                        if (g == 0) { ok = false; }
                    }
                    if (ok == true) {
                        pend_sym = g;
                        after = 2;
                        mode = 1;
                        opnd_top = 0;
                        oper_top = 0;
                        ustk = 0;
                        expect_opnd = true;
                    }
                } else if (tk == 28) {
                    /* 空语句 */
                    cur_tok = cur_tok + 1;
                    nd = node_cnt + 1; node_cnt = nd;
                    nb = 520100 + (nd - 1) * 8;
                    store(nb, 6); store(nb + 1, 0); store(nb + 2, 0); store(nb + 3, 0);
                    store(nb + 4, 0); store(nb + 5, 0); store(nb + 6, 0); store(nb + 7, 0);
                    item = nd;
                } else if (tk == 30 || tk == 33 || tk == 34) {
                    /* write_byte / printi / printb ( */
                    pend_kind = tk;
                    cur_tok = cur_tok + 1;
                    if (load(400100 + cur_tok * 4) != 26) { ok = false; }
                    if (ok == true) {
                        cur_tok = cur_tok + 1;
                        after = 5;
                        mode = 1;
                        opnd_top = 0;
                        oper_top = 0;
                        ustk = 0;
                        expect_opnd = true;
                    }
                } else if (tk == 32) {
                    /* store ( */
                    cur_tok = cur_tok + 1;
                    if (load(400100 + cur_tok * 4) != 26) { ok = false; }
                    if (ok == true) {
                        cur_tok = cur_tok + 1;
                        after = 6;
                        mode = 1;
                        opnd_top = 0;
                        oper_top = 0;
                        ustk = 0;
                        expect_opnd = true;
                    }
                } else {
                    ok = false;
                }
            }
        }
        /* -------- 语句挂接级联：把完成的语句挂到最近的帧 -------- */
        if (ok == true && done == false && item > 0) {
            cascading = true;
            while (cascading == true && ok == true) {
                if (ctx_top == 0) { ok = false; }
                else {
                    fb = 1000100 + (ctx_top - 1) * 16;
                    ft = load(fb);
                    if (ft == 1) {
                        /* BLOCK 帧：挂到语句链尾 */
                        blk = load(fb + 1);
                        tail = load(fb + 2);
                        if (tail == 0) {
                            store(520100 + (blk - 1) * 8 + 1, item);
                        } else {
                            store(520100 + (tail - 1) * 8 + 7, item);
                        }
                        store(fb + 2, item);
                        cascading = false;
                    } else if (ft == 2) {
                        /* IF 帧：先挂 then，再看 else（else 与最近 if 配对） */
                        ifn = load(fb + 1);
                        stt = load(fb + 3);
                        if (stt == 0) {
                            store(520100 + (ifn - 1) * 8 + 2, item);
                            if (load(400100 + cur_tok * 4) == 8) {
                                cur_tok = cur_tok + 1;
                                store(fb + 3, 1);
                                cascading = false;
                            } else {
                                item = ifn;
                                ctx_top = ctx_top - 1;
                            }
                        } else {
                            store(520100 + (ifn - 1) * 8 + 3, item);
                            item = ifn;
                            ctx_top = ctx_top - 1;
                        }
                    } else {
                        /* WHILE 帧：挂 body 后弹出，节点继续向上级联 */
                        wn = load(fb + 1);
                        store(520100 + (wn - 1) * 8 + 2, item);
                        item = wn;
                        ctx_top = ctx_top - 1;
                    }
                }
            }
            item = 0;
            after = 0;
        }
    }

    /* ================= 阶段 4：目标代码生成 =================
     * 寄存器约定：表达式每个中间结果占用一个全新的虚拟寄存器（reg_nxt
     * 单调递增、从不复用），任何寄存器都是先写后读，满足 VM 初始化检查。
     * 变量一符一号 .int vN（N=符号编号）；标号 L1.. 单调分配；输出确定。 */
    if (ok == true) {
        /* 文件头 ".target cminus-reg-v1\n" + 空行（与 C 版输出格式一致） */
        w = 1344100; wl = 22;
        i2 = 0;
        while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
        w = 1344128; wl = 1;
        i2 = 0;
        while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
        /* .int vN 声明（符号编号即槽位号，声明顺序） */
        s = 1;
        while (s < sym_nxt) {
            w = 1344122; wl = 6;
            i2 = 0;
            while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            n2 = s;
            if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
            d = 0;
            while (n2 >= 10) {
                dg = n2 - (n2 / 10) * 10;
                store(1302868 + d, dg);
                d = d + 1;
                n2 = n2 / 10;
            }
            store(1302868 + d, n2);
            d = d + 1;
            while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
            w = 1344128; wl = 1;
            i2 = 0;
            while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            s = s + 1;
        }
        /* 空行 + "main:" */
        w = 1344128; wl = 1;
        i2 = 0;
        while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
        w = 1344129; wl = 6;
        i2 = 0;
        while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
        /* 压入程序块语句链（经 TMP 逆序） */
        chn = load(520100 + (prog_blk - 1) * 8 + 1);
        tmp_top = 0;
        h = chn;
        while (h != 0) {
            store(1292868 + tmp_top, h);
            tmp_top = tmp_top + 1;
            h = load(520100 + (h - 1) * 8 + 7);
        }
        while (tmp_top > 0) {
            tmp_top = tmp_top - 1;
            store(1152868 + task_top * 4, 1);
            store(1152868 + task_top * 4 + 1, load(1292868 + tmp_top));
            store(1152868 + task_top * 4 + 2, 0);
            store(1152868 + task_top * 4 + 3, 0);
            task_top = task_top + 1;
        }
        /* -------- 任务主循环：逆序压栈、顺序弹出 = 指令发射顺序 -------- */
        while (task_top > 0 && ok == true) {
            task_top = task_top - 1;
            tb = 1152868 + task_top * 4;
            tt = load(tb);
            f1 = load(tb + 1);
            f2 = load(tb + 2);
            if (tt == 1) {
                /* ---- STMT：按节点种类展开子任务 ---- */
                n = f1;
                nb = 520100 + (n - 1) * 8;
                op = load(nb);
                if (op == 1) {
                    /* BLOCK：压入其语句链 */
                    chn = load(nb + 1);
                    tmp_top = 0;
                    h = chn;
                    while (h != 0) {
                        store(1292868 + tmp_top, h);
                        tmp_top = tmp_top + 1;
                        h = load(520100 + (h - 1) * 8 + 7);
                    }
                    while (tmp_top > 0) {
                        tmp_top = tmp_top - 1;
                        store(1152868 + task_top * 4, 1);
                        store(1152868 + task_top * 4 + 1, load(1292868 + tmp_top));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    }
                } else if (op == 2) {
                    /* DECL：有初始化则 求值+store */
                    if (load(nb + 1) != 0) {
                        store(1152868 + task_top * 4, 9);
                        store(1152868 + task_top * 4 + 1, load(nb + 6));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 5);
                        store(1152868 + task_top * 4 + 1, load(nb + 1));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    }
                } else if (op == 3) {
                    /* ASSIGN */
                    store(1152868 + task_top * 4, 9);
                    store(1152868 + task_top * 4 + 1, load(nb + 6));
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 5);
                    store(1152868 + task_top * 4 + 1, load(nb + 1));
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                } else if (op == 4) {
                    /* IF：cjmp 展开；有 else 用三个标号，否则两个 */
                    l1 = lbl_nxt;
                    l2 = l1 + 1;
                    l3 = l1 + 2;
                    lbl_nxt = l1 + 3;
                    if (load(nb + 3) != 0) {
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l3);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        chn = load(nb + 3);
                        tmp_top = 0;
                        h = chn;
                        while (h != 0) {
                            store(1292868 + tmp_top, h);
                            tmp_top = tmp_top + 1;
                            h = load(520100 + (h - 1) * 8 + 7);
                        }
                        while (tmp_top > 0) {
                            tmp_top = tmp_top - 1;
                            store(1152868 + task_top * 4, 1);
                            store(1152868 + task_top * 4 + 1, load(1292868 + tmp_top));
                            store(1152868 + task_top * 4 + 2, 0);
                            store(1152868 + task_top * 4 + 3, 0);
                            task_top = task_top + 1;
                        }
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l2);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 3);
                        store(1152868 + task_top * 4 + 1, l3);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    } else {
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l2);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    }
                    chn = load(nb + 2);
                    tmp_top = 0;
                    h = chn;
                    while (h != 0) {
                        store(1292868 + tmp_top, h);
                        tmp_top = tmp_top + 1;
                        h = load(520100 + (h - 1) * 8 + 7);
                    }
                    while (tmp_top > 0) {
                        tmp_top = tmp_top - 1;
                        store(1152868 + task_top * 4, 1);
                        store(1152868 + task_top * 4 + 1, load(1292868 + tmp_top));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    }
                    store(1152868 + task_top * 4, 2);
                    store(1152868 + task_top * 4 + 1, l1);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    if (load(nb + 3) != 0) {
                        store(1152868 + task_top * 4, 4);
                        store(1152868 + task_top * 4 + 1, l1);
                        store(1152868 + task_top * 4 + 2, l2);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    } else {
                        store(1152868 + task_top * 4, 4);
                        store(1152868 + task_top * 4 + 1, l1);
                        store(1152868 + task_top * 4 + 2, l2);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    }
                    store(1152868 + task_top * 4, 5);
                    store(1152868 + task_top * 4 + 1, load(nb + 1));
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                } else if (op == 5) {
                    /* WHILE：Ltop 求值条件，cjmp 真进体、假出循环 */
                    l1 = lbl_nxt;
                    l2 = l1 + 1;
                    l3 = l1 + 2;
                    lbl_nxt = l1 + 3;
                    store(1152868 + task_top * 4, 2);
                    store(1152868 + task_top * 4 + 1, l3);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 3);
                    store(1152868 + task_top * 4 + 1, l1);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    chn = load(nb + 2);
                    tmp_top = 0;
                    h = chn;
                    while (h != 0) {
                        store(1292868 + tmp_top, h);
                        tmp_top = tmp_top + 1;
                        h = load(520100 + (h - 1) * 8 + 7);
                    }
                    while (tmp_top > 0) {
                        tmp_top = tmp_top - 1;
                        store(1152868 + task_top * 4, 1);
                        store(1152868 + task_top * 4 + 1, load(1292868 + tmp_top));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    }
                    store(1152868 + task_top * 4, 2);
                    store(1152868 + task_top * 4 + 1, l2);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 4);
                    store(1152868 + task_top * 4 + 1, l2);
                    store(1152868 + task_top * 4 + 2, l3);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 5);
                    store(1152868 + task_top * 4 + 1, load(nb + 1));
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 2);
                    store(1152868 + task_top * 4 + 1, l1);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                } else if (op == 6) {
                    /* EMPTY：无代码 */
                    vl = 0;
                } else if (op == 13) {
                    /* IO 语句 */
                    if (load(nb + 2) == 30) {
                        store(1152868 + task_top * 4, 10);
                    } else if (load(nb + 2) == 33) {
                        store(1152868 + task_top * 4, 11);
                    } else {
                        store(1152868 + task_top * 4, 12);
                    }
                    store(1152868 + task_top * 4 + 1, 0);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 5);
                    store(1152868 + task_top * 4 + 1, load(nb + 1));
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                } else {
                    /* op == 14：store(addr, value) 语句 */
                    store(1152868 + task_top * 4, 13);
                    store(1152868 + task_top * 4 + 1, 0);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 5);
                    store(1152868 + task_top * 4 + 1, load(nb + 2));
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 5);
                    store(1152868 + task_top * 4 + 1, load(nb + 1));
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                }
            } else if (tt == 5) {
                /* ---- EVAL：表达式求值，结果寄存器压入 RESULT 栈 ---- */
                n = f1;
                nb = 520100 + (n - 1) * 8;
                op = load(nb);
                if (op == 7 || op == 8) {
                    /* 常量：movn value, r */
                    r = reg_nxt;
                    reg_nxt = reg_nxt + 1;
                    vl = load(nb + 1);
                    w = 1344135; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344139; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344247; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = vl;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344234; wl = 3;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = r;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344128; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    store(1272868 + res_top, r);
                    res_top = res_top + 1;
                } else if (op == 9) {
                    /* 变量引用：load [vN], r */
                    r = reg_nxt;
                    reg_nxt = reg_nxt + 1;
                    w = 1344135; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344146; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344237; wl = 3;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = load(nb + 6);
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344240; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344234; wl = 3;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = r;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344128; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    store(1272868 + res_top, r);
                    res_top = res_top + 1;
                } else if (op == 15) {
                    /* read_byte()：readb r */
                    r = reg_nxt;
                    reg_nxt = reg_nxt + 1;
                    w = 1344135; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344194; wl = 5;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344232; wl = 2;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = r;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344128; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    store(1272868 + res_top, r);
                    res_top = res_top + 1;
                } else if (op == 16 || op == 11) {
                    /* load(a) / 一元运算：后序结合 */
                    store(1152868 + task_top * 4, 6);
                    store(1152868 + task_top * 4 + 1, n);
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                    store(1152868 + task_top * 4, 5);
                    if (op == 16) {
                        store(1152868 + task_top * 4 + 1, load(nb + 1));
                    } else {
                        store(1152868 + task_top * 4 + 1, load(nb + 2));
                    }
                    store(1152868 + task_top * 4 + 2, 0);
                    store(1152868 + task_top * 4 + 3, 0);
                    task_top = task_top + 1;
                } else {
                    /* op == 10 二元运算 */
                    op = load(nb + 1);
                    if (op == 20) {
                        /* a && b：短路；R 为结果寄存器（0/1）。
                         * 弹栈顺序：EVAL lhs, CJMP, L1, EVAL rhs, MOVPOP, JMP l3,
                         * L2(movn 0), l3, PUSHREG——结果寄存器最后压栈。 */
                        rd = reg_nxt;
                        reg_nxt = reg_nxt + 1;
                        l1 = lbl_nxt;
                        l2 = l1 + 1;
                        l3 = l1 + 2;
                        lbl_nxt = l1 + 3;
                        store(1152868 + task_top * 4, 14);
                        store(1152868 + task_top * 4 + 1, rd);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l3);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 8);
                        store(1152868 + task_top * 4 + 1, rd);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l2);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 3);
                        store(1152868 + task_top * 4 + 1, l3);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 7);
                        store(1152868 + task_top * 4 + 1, rd);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 5);
                        store(1152868 + task_top * 4 + 1, load(520100 + (n - 1) * 8 + 3));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l1);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 4);
                        store(1152868 + task_top * 4 + 1, l1);
                        store(1152868 + task_top * 4 + 2, l2);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 5);
                        store(1152868 + task_top * 4 + 1, load(520100 + (n - 1) * 8 + 2));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    } else if (op == 21) {
                        /* a || b：短路；结果寄存器最后压栈 */
                        rd = reg_nxt;
                        reg_nxt = reg_nxt + 1;
                        l1 = lbl_nxt;
                        l2 = l1 + 1;
                        l3 = l1 + 2;
                        lbl_nxt = l1 + 3;
                        store(1152868 + task_top * 4, 14);
                        store(1152868 + task_top * 4 + 1, rd);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l3);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 7);
                        store(1152868 + task_top * 4 + 1, rd);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 5);
                        store(1152868 + task_top * 4 + 1, load(520100 + (n - 1) * 8 + 3));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l2);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 3);
                        store(1152868 + task_top * 4 + 1, l3);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 8);
                        store(1152868 + task_top * 4 + 1, rd);
                        store(1152868 + task_top * 4 + 2, 1);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 2);
                        store(1152868 + task_top * 4 + 1, l1);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 4);
                        store(1152868 + task_top * 4 + 1, l1);
                        store(1152868 + task_top * 4 + 2, l2);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 5);
                        store(1152868 + task_top * 4 + 1, load(520100 + (n - 1) * 8 + 2));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    } else {
                        /* 算术/关系/相等：后序结合 */
                        store(1152868 + task_top * 4, 6);
                        store(1152868 + task_top * 4 + 1, n);
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 5);
                        store(1152868 + task_top * 4 + 1, load(520100 + (n - 1) * 8 + 3));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                        store(1152868 + task_top * 4, 5);
                        store(1152868 + task_top * 4 + 1, load(520100 + (n - 1) * 8 + 2));
                        store(1152868 + task_top * 4 + 2, 0);
                        store(1152868 + task_top * 4 + 3, 0);
                        task_top = task_top + 1;
                    }
                }
            } else if (tt == 6) {
                /* ---- EPOST：操作数已求值，从 RESULT 栈取寄存器并结合 ---- */
                n = f1;
                nb = 520100 + (n - 1) * 8;
                op = load(nb);
                if (op == 16) {
                    /* load(a)：mload ra, r */
                    ra = load(1272868 + (res_top - 1));
                    res_top = res_top - 1;
                    r = reg_nxt;
                    reg_nxt = reg_nxt + 1;
                    w = 1344135; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344205; wl = 5;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344232; wl = 2;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = ra;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344234; wl = 3;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = r;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344128; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    store(1272868 + res_top, r);
                    res_top = res_top + 1;
                } else if (op == 11) {
                    /* 一元 + - !：mov / neg / not */
                    u = load(nb + 1);
                    rs = load(1272868 + (res_top - 1));
                    res_top = res_top - 1;
                    r = reg_nxt;
                    reg_nxt = reg_nxt + 1;
                    w = 1344135; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    if (u == 1) { w = 1344143; wl = 3; }
                    else if (u == 2) { w = 1344169; wl = 3; }
                    else { w = 1344172; wl = 3; }
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344232; wl = 2;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = rs;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344234; wl = 3;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = r;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344128; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    store(1272868 + res_top, r);
                    res_top = res_top + 1;
                } else {
                    /* 二元算术/关系/相等：op rl, rr, r */
                    op = load(nb + 1);
                    rr = load(1272868 + (res_top - 1));
                    res_top = res_top - 1;
                    rl = load(1272868 + (res_top - 1));
                    res_top = res_top - 1;
                    r = reg_nxt;
                    reg_nxt = reg_nxt + 1;
                    if (op == 10) { frag_off = 1344155; frag_len = 3; }
                    else if (op == 11) { frag_off = 1344158; frag_len = 3; }
                    else if (op == 12) { frag_off = 1344161; frag_len = 5; }
                    else if (op == 13) { frag_off = 1344166; frag_len = 3; }
                    else if (op == 14) { frag_off = 1344175; frag_len = 2; }
                    else if (op == 15) { frag_off = 1344177; frag_len = 2; }
                    else if (op == 16) { frag_off = 1344179; frag_len = 2; }
                    else if (op == 17) { frag_off = 1344181; frag_len = 2; }
                    else if (op == 18) { frag_off = 1344183; frag_len = 2; }
                    else { frag_off = 1344185; frag_len = 2; }
                    w = 1344135; wl = 4;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = frag_off; wl = frag_len;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    w = 1344232; wl = 2;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = rl;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344234; wl = 3;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = rr;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344234; wl = 3;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    n2 = r;
                    if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                    d = 0;
                    while (n2 >= 10) {
                        dg = n2 - (n2 / 10) * 10;
                        store(1302868 + d, dg);
                        d = d + 1;
                        n2 = n2 / 10;
                    }
                    store(1302868 + d, n2);
                    d = d + 1;
                    while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                    w = 1344128; wl = 1;
                    i2 = 0;
                    while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                    store(1272868 + res_top, r);
                    res_top = res_top + 1;
                }
            } else if (tt == 2) {
                /* LABEL：Ln: */
                w = 1344252; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f1;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344246; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            } else if (tt == 3) {
                /* JMP：jmp Ln */
                w = 1344135; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344187; wl = 3;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344244; wl = 2;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f1;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            } else if (tt == 4) {
                /* CJMP：cjmp rc, Lt, Lf */
                rc = load(1272868 + (res_top - 1));
                res_top = res_top - 1;
                w = 1344135; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344190; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344232; wl = 2;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = rc;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344241; wl = 3;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f1;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344241; wl = 3;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f2;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            } else if (tt == 7) {
                /* MOVPOP：mov rs, rd（rhs 移入结果寄存器） */
                rs = load(1272868 + (res_top - 1));
                res_top = res_top - 1;
                w = 1344135; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344143; wl = 3;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344232; wl = 2;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = rs;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344234; wl = 3;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f1;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            } else if (tt == 8) {
                /* MOVN：movn value, rd */
                w = 1344135; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344139; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344247; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f2;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344234; wl = 3;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f1;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            } else if (tt == 9) {
                /* STORE：store rs, [vN] */
                rs = load(1272868 + (res_top - 1));
                res_top = res_top - 1;
                w = 1344135; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344150; wl = 5;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344232; wl = 2;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = rs;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344248; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = f1;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344240; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            } else if (tt == 10 || tt == 11 || tt == 12) {
                /* WRITEB / PRINTI / PRINTB：mnem rs */
                rs = load(1272868 + (res_top - 1));
                res_top = res_top - 1;
                w = 1344135; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                if (tt == 10) { w = 1344199; wl = 6; }
                else if (tt == 11) { w = 1344216; wl = 6; }
                else { w = 1344222; wl = 6; }
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344232; wl = 2;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = rs;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            } else if (tt == 14) {
                /* PUSHREG：结果寄存器入栈（&& / || 的最终结果） */
                store(1272868 + res_top, f1);
                res_top = res_top + 1;
            } else {
                /* tt == 13：MSTORE，mstore rv, ra */
                rv = load(1272868 + (res_top - 1));
                res_top = res_top - 1;
                ra = load(1272868 + (res_top - 1));
                res_top = res_top - 1;
                w = 1344135; wl = 4;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344210; wl = 6;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                w = 1344232; wl = 2;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = rv;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344234; wl = 3;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
                n2 = ra;
                if (n2 < 0) { write_byte(45); n2 = 0 - n2; }
                d = 0;
                while (n2 >= 10) {
                    dg = n2 - (n2 / 10) * 10;
                    store(1302868 + d, dg);
                    d = d + 1;
                    n2 = n2 / 10;
                }
                store(1302868 + d, n2);
                d = d + 1;
                while (d > 0) { d = d - 1; write_byte(48 + load(1302868 + d)); }
                w = 1344128; wl = 1;
                i2 = 0;
                while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
            }
        }
        /* 程序结束：halt */
        w = 1344135; wl = 4;
        i2 = 0;
        while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
        w = 1344228; wl = 4;
        i2 = 0;
        while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
        w = 1344128; wl = 1;
        i2 = 0;
        while (i2 < wl) { write_byte(load(w + i2)); i2 = i2 + 1; }
    }
}
