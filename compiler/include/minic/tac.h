#ifndef MINIC_TAC_H
#define MINIC_TAC_H

/*
 * TAC 数据结构与 AST -> TAC 翻译接口。
 *
 * 依据 docs/TAC与优化规格说明书.md 第 2、3、4、5 章和
 * docs/系统架构与模块接口设计.md 第 4.4 节。
 *
 * 依赖 minic/common.h（SourceSpan、MinicType）与
 * minic/diagnostic.h（DiagnosticList）。不依赖 AST 头文件，
 * 翻译入口只以前置声明方式使用 AstProgram / SemanticInfo。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "minic/common.h"
#include "minic/diagnostic.h"
#include "minic/symbol.h" /* MinicType */

typedef struct AstProgram AstProgram;
typedef struct SemanticInfo SemanticInfo;

/* ---------------- 操作数 ---------------- */

typedef enum {
    TAC_OPERAND_CONST_INT = 0,
    TAC_OPERAND_CONST_BOOL,
    TAC_OPERAND_VARIABLE,   /* 源变量，索引即 symbol_id，文本名 v<index> */
    TAC_OPERAND_TEMPORARY,  /* 临时变量，文本名 t<index+1> */
    TAC_OPERAND_LABEL       /* 标号，文本名 L<index+1> */
} TacOperandKind;

typedef struct {
    TacOperandKind kind;
    union {
        int32_t int_value;   /* CONST_INT */
        bool bool_value;     /* CONST_BOOL */
        uint32_t index;      /* VARIABLE / TEMPORARY / LABEL 的编号 */
    } as;
} TacOperand;

TacOperand tac_const_int(int32_t value);
TacOperand tac_const_bool(bool value);
TacOperand tac_variable(uint32_t symbol_id);
TacOperand tac_temporary(uint32_t index);   /* index 从 0 起，文本名 t<index+1> */
TacOperand tac_label(uint32_t index);       /* index 从 0 起，文本名 L<index+1> */

/* 操作数文本形式（v1 / t1 / L1 / 42 / true），写入 buf（>= 24 字节）。 */
void tac_operand_to_string(const TacOperand *operand, char *buf, size_t buf_size);

bool tac_operand_is_value(const TacOperand *operand); /* 常量、变量或临时变量 */

/* ---------------- 指令 ---------------- */

typedef enum {
    TAC_OP_ADD = 0, TAC_OP_SUB, TAC_OP_MUL, TAC_OP_DIV,
    TAC_OP_LT, TAC_OP_GT, TAC_OP_LE, TAC_OP_GE, TAC_OP_EQ, TAC_OP_NE
} TacBinaryOp;

typedef enum { TAC_UNOP_NEG = 0, TAC_UNOP_NOT } TacUnaryOp;

typedef enum {
    TAC_INSN_CONST = 0, /* x = n              (result = 常量) */
    TAC_INSN_BINARY,    /* x = y op z         (op1、op2 读，result 写) */
    TAC_INSN_UNARY,     /* x = op y           (op1 读，result 写) */
    TAC_INSN_COPY,      /* x = y              (op1 读，result 写) */
    TAC_INSN_CJMP,      /* Cjmp(x, L1, L2)    (op1=条件, op2=L真, op3=L假) */
    TAC_INSN_JMP,       /* Jmp L              (op1=L) */
    TAC_INSN_LABEL,     /* Label L            (op1=L) */
    TAC_INSN_READ_BYTE, /* x = ReadByte()     (result 写；0..255，EOF 为 -1) */
    TAC_INSN_WRITE_BYTE,/* WriteByte(x)       (op1 读) */
    TAC_INSN_LOAD_MEM,  /* x = LoadMem(a)     (op1 读地址, result 写；按 32 位字编号) */
    TAC_INSN_STORE_MEM, /* StoreMem(a, x)     (op1=地址, op2=值；按 32 位字编号) */
    TAC_INSN_PRINT_INT, /* PrintInt(x)        (op1 读) */
    TAC_INSN_PRINT_BOOL /* PrintBool(x)       (op1 读) */
} TacOpcode;

typedef struct {
    uint32_t instruction_id; /* 生成时从 1 连续编号；优化不重新编号，允许空缺 */
    TacOpcode opcode;
    uint8_t operator;        /* BINARY 时为 TacBinaryOp，UNARY 时为 TacUnaryOp，其余为 0 */
    TacOperand op1;
    TacOperand op2;
    TacOperand op3;
    TacOperand result;       /* 无结果时 kind 置为 TAC_OPERAND_LABEL 且 index=0 作“空”标记 */
    SourceSpan span;         /* 源位置；优化修改原指令时继承，合并取结果变量原赋值位置 */
} TacInstruction;

extern const TacOperand TAC_NO_OPERAND;

/* 指令文本形式，写入 buf（>= 96 字节）。 */
void tac_instruction_to_string(const TacInstruction *insn, char *buf, size_t buf_size);

/* 该指令是否可能引发运行时错误（除零、32 位溢出、write_byte 取值
 * 范围或 load/store 地址越界）。 */
bool tac_instruction_may_trap(const TacInstruction *insn);

/* ---------------- 程序 ---------------- */

typedef struct {
    uint32_t symbol_id;          /* 变量唯一编号，内部名 v<symbol_id> */
    const char *source_name;     /* 源名称（借用，生命周期由调用方保证） */
    MinicType type;
    uint32_t scope_id;
    bool main_outer;             /* 是否位于 main 最外层作用域 */
    SourceSpan declaration_span;
} TacVariable;

typedef struct {
    uint32_t index;              /* 标号编号，文本名 L<index+1> */
    SourceSpan span;
} TacLabel;

typedef struct TacProgram {
    TacInstruction *instructions;
    size_t instruction_count;
    size_t instruction_capacity;

    TacVariable *variables;      /* 按 symbol_id 升序 */
    size_t variable_count;

    MinicType *temporary_types;  /* 下标 0 对应 t1 */
    size_t temporary_count;

    TacLabel *labels;            /* 标号表 */
    size_t label_count;
} TacProgram;

void tac_program_init(TacProgram *program);
/* 释放程序拥有的全部数组；source_name 等借用指针不释放。 */
void tac_program_destroy(TacProgram *program);
/* 深拷贝（优化器使用，保证输入 TacProgram 不被修改）。 */
bool tac_program_clone(const TacProgram *src, TacProgram *out);

/*
 * AST -> TAC 翻译。只接受语义检查通过的 AST；
 * 内部不变量失败时向 diagnostics 追加 DIAG_IR 诊断并返回 false。
 */
bool tac_generate(const AstProgram *program,
                  const SemanticInfo *semantic,
                  TacProgram **out_tac,
                  DiagnosticList *diagnostics);

/*
 * TAC 合法性检查（规格 3.4）：赋值目标合法、操作数与结果类型
 * 符合 MiniC 类型规则、Cjmp 条件为 bool、每个标号最多定义一次、
 * 所有跳转目标均已定义、临时变量与源变量名称不冲突。
 */
bool tac_validate(const TacProgram *program, DiagnosticList *diagnostics);

/* 文本序列化（规格 3.2），每条指令一行。 */
void tac_print(const TacProgram *program, FILE *out);

#endif /* MINIC_TAC_H */
