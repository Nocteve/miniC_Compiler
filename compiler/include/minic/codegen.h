#ifndef MINIC_CODEGEN_H
#define MINIC_CODEGEN_H

/*
 * MiniC 寄存器目标代码生成模块（codegen_reg.c）。
 *
 * 依据 docs/寄存器目标指令集与虚拟机规格说明书.md v1.0 实现：
 *   - 目标机标识 .target cminus-reg-v1
 *   - 课件原有指令：movn/mov/load/store/add/sub/times/div/printi/printb
 *   - 项目扩展指令：neg/not/lt/gt/le/ge/eq/ne/jmp/cjmp/halt
 *   - 字节控制台与内存访问指令：readb/writeb/mload/mstore
 *     （load/store 的地址按 32 位字编号）
 *   - 虚拟寄存器 r1..rn：TAC 临时变量 ti 固定映射到 ri（TAC 操作数为
 *     TAC_OPERAND_TEMPORARY、as.index = i - 1），常量与源变量操作数通过
 *     辅助寄存器（编号从 temporary_count + 1 起）暂存，分配按 TAC 指令
 *     确定且唯一
 *   - 源变量使用命名存储单元（v<symbol_id>），生成 .int 声明，
 *     通过 load/store 访问；临时变量不生成 .int
 *   - main 入口标号与末尾 halt
 *
 * 本头文件定义 TargetProgram（目标程序内存表示）与统一后端入口
 * CodegenBackend（架构文档 4.6）。目标文件与映射文件由
 * target_write_asm / target_write_map / target_write_files 写出：
 *
 *   program.asm       .target cminus-reg-v1 + .int 声明 + 指令区（LF 换行）
 *   program.map.json  目标指令编号 → TAC 指令编号与源位置、
 *                        临时变量 → 虚拟寄存器、变量 → 源名称/类型/作用域
 *                        （规格 3.2；虚拟机据此报告源名称与源位置）
 *
 * 输入接口：minic/tac.h。变量元数据（源名称、类型、
 * 作用域、main 最外层标记）由 TacProgram.variables 与 temporary_types
 * 携带，因此本后端不读取 SemanticInfo 内容，该参数允许传入 NULL。
 * 诊断通过 minic/diagnostic.h 的 diag_report 追加（DIAG_INTERNAL /
 * DIAG_TARGET）。
 *
 * 内存管理：TargetProgram 使用 malloc 动态数组，调用方用
 * target_program_destroy 统一释放（可与编译内存区共存）。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "minic/common.h"
#include "minic/diagnostic.h"
#include "minic/tac.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TARGET_NAME "cminus-reg-v1"
#define TARGET_MAX_OPERANDS 3
#define TARGET_TEXT_LEN 64
#define TARGET_PATH_LEN 260

typedef enum {
    TARGET_OP_MOVN,   /* movn n, r            */
    TARGET_OP_MOV,    /* mov r1, r2           */
    TARGET_OP_LOAD,   /* load [x], r          */
    TARGET_OP_STORE,  /* store r, [x]         */
    TARGET_OP_ADD,    /* add r1, r2, r3       */
    TARGET_OP_SUB,    /* sub r1, r2, r3       */
    TARGET_OP_TIMES,  /* times r1, r2, r3     */
    TARGET_OP_DIV,    /* div r1, r2, r3       */
    TARGET_OP_NEG,    /* neg r1, r2           */
    TARGET_OP_NOT,    /* not r1, r2           */
    TARGET_OP_LT,     /* lt r1, r2, r3        */
    TARGET_OP_GT,     /* gt r1, r2, r3        */
    TARGET_OP_LE,     /* le r1, r2, r3        */
    TARGET_OP_GE,     /* ge r1, r2, r3        */
    TARGET_OP_EQ,     /* eq r1, r2, r3        */
    TARGET_OP_NE,     /* ne r1, r2, r3        */
    TARGET_OP_JMP,    /* jmp L                */
    TARGET_OP_CJMP,   /* cjmp r, L1, L2       */
    TARGET_OP_PRINTI, /* printi r（课件兼容） */
    TARGET_OP_PRINTB, /* printb r（课件兼容） */
    TARGET_OP_LABEL,  /* 标号定义 L:（写出为独立行） */
    TARGET_OP_HALT,   /* halt                 */
    TARGET_OP_READB,  /* readb r              */
    TARGET_OP_WRITEB, /* writeb r             */
    TARGET_OP_MLOAD,  /* mload rAddr, rDst    */
    TARGET_OP_MSTORE  /* mstore rValue, rAddr */
} TargetOpcode;

typedef enum {
    TARGET_OPERAND_NONE,
    TARGET_OPERAND_REG,    /* 虚拟寄存器，text="r3" */
    TARGET_OPERAND_VAR,    /* 存储单元，  text="v1"（写出为 [v1]） */
    TARGET_OPERAND_IMM,    /* 32 位立即数 */
    TARGET_OPERAND_LABEL   /* 标号，      text="L2" */
} TargetOperandKind;

typedef struct {
    TargetOperandKind kind;
    char text[TARGET_TEXT_LEN];
    int32_t immediate; /* kind == TARGET_OPERAND_IMM 时有效 */
} TargetOperand;

typedef struct {
    TargetOpcode opcode;
    TargetOperand operands[TARGET_MAX_OPERANDS];
    int operand_count;
    uint32_t tac_id; /* 生成该目标指令的 TAC 指令编号（映射文件用） */
    bool has_tac_id;
    SourceSpan span; /* 对应源位置（映射文件用） */
    bool has_span;
} TargetInstruction;

/* 变量映射表条目：内部名、源名称、类型、作用域、是否 main 最外层。 */
typedef struct {
    char ir_name[TARGET_TEXT_LEN];
    char *source_name;                 /* 动态拥有，不限制长度；临时变量为空字符串 */
    char type_name[8];                 /* "int" 或 "bool" */
    int scope_id;
    bool main_outer;
    bool is_temporary;
    SourceSpan declaration_span;
    bool has_declaration_span;
} TargetVariableInfo;

/* TAC 临时变量与虚拟寄存器的对应关系。 */
typedef struct {
    char temp_name[TARGET_TEXT_LEN];
    uint32_t register_number;
} TargetTempReg;

typedef struct {
    char target_name[32];
    char *source_file; /* 动态拥有，可能为 NULL 或空字符串 */

    char **variable_decls; /* 需要 .int 声明的存储单元（仅源变量，声明顺序） */
    size_t variable_decl_count;
    size_t variable_decl_capacity;

    TargetInstruction *instructions; /* 顺序即目标文件条目顺序 */
    size_t instruction_count;
    size_t instruction_capacity;

    TargetVariableInfo *variables; /* 源变量 + 临时变量的映射元数据 */
    size_t variable_count;
    size_t variable_capacity;

    TargetTempReg *temp_regs; /* t1..tN 的寄存器映射 */
    size_t temp_reg_count;
    size_t temp_reg_capacity;
} TargetProgram;

void target_program_init(TargetProgram *program);
void target_program_destroy(TargetProgram *program);

/* 统一代码生成后端入口（架构文档 4.6）。semantic 可为 NULL。 */
typedef struct {
    const char *target_name;
    bool (*generate)(const TacProgram *tac,
                     const SemanticInfo *semantic,
                     TargetProgram **out_target,
                     DiagnosticList *diagnostics);
} CodegenBackend;

extern const CodegenBackend REG_BACKEND;

/* 使用 REG_BACKEND 生成目标程序的便捷入口，等价于 REG_BACKEND.generate。 */
bool codegen_generate_reg(const TacProgram *tac,
                          const SemanticInfo *semantic,
                          TargetProgram **out_target,
                          DiagnosticList *diagnostics);

/*
 * 写出目标文件与源位置映射文件（UTF-8、LF 换行）。
 * 返回 false 表示文件写入失败（调用方可按 DIAG_IO 记录诊断）。
 */
bool target_write_asm(const TargetProgram *program, const char *path);
bool target_write_map(const TargetProgram *program, const char *path);

/* 同时写出 <base>.asm 与 <base>.map.json。 */
bool target_write_files(const TargetProgram *program, const char *base_path);

#ifdef __cplusplus
}
#endif

#endif /* MINIC_CODEGEN_H */
