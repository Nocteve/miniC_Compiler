/*
 * 寄存器后端单元测试。
 *
 * 对接真实头文件编译验证 codegen.h / codegen_reg.c、tac.h 和
 * common.h/diagnostic.h：
 *
 *   gcc -std=c17 -Wall -Wextra -Werror \
 *       -I compiler/include \
 *       tests/backend/test_codegen.c compiler/src/codegen_reg.c -o test_codegen
 *
 * 不链接 diagnostic.c，本文件提供 diag_report 的测试 shim。
 *
 * 用法：test_codegen <work-dir>
 *   在 <work-dir> 下写出 program1.asm/.map.json 与 program2.asm/.map.json，
 *   由 run_backend_tests.sh 与 golden 文件比对。
 */

#include "minic/codegen.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- diagnostic.h 的测试 shim（真实实现由 diagnostic.c 提供） ---- */

static char *dup_string_for_shim(const char *text)
{
    size_t length = strlen(text);
    char *copy = (char *)malloc(length + 1);
    if (copy != NULL)
        memcpy(copy, text, length + 1);
    return copy;
}

typedef struct {
    char *text;
} ShimMessage;

static ShimMessage *shim_messages = NULL;
static size_t shim_count = 0;
static size_t shim_capacity = 0;

bool diag_report(DiagnosticList *list, DiagnosticStage stage, SourceSpan span,
                 const char *format, ...)
{
    char buffer[512];
    va_list args;
    (void)list;
    (void)stage;
    (void)span;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (shim_count == shim_capacity) {
        size_t capacity = shim_capacity == 0 ? 8 : shim_capacity * 2;
        ShimMessage *grown =
            (ShimMessage *)realloc(shim_messages, capacity * sizeof(ShimMessage));
        if (grown == NULL)
            return false;
        shim_messages = grown;
        shim_capacity = capacity;
    }
    shim_messages[shim_count].text = dup_string_for_shim(buffer);
    if (shim_messages[shim_count].text == NULL)
        return false;
    shim_count++;
    return true;
}

/* ---- TAC 构造辅助 ---- */

static int failures = 0;
static int checks = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        checks++;                                                         \
        if (!(condition)) {                                               \
            failures++;                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,       \
                    #condition);                                          \
        }                                                                 \
    } while (0)

static SourceSpan span_of(const char *file, uint32_t line, uint32_t column)
{
    SourceSpan span;
    span.file = file;
    span.line = line;
    span.column = column;
    span.offset = 0;
    span.length = 1;
    return span;
}

static TacOperand const_int(int32_t value)
{
    TacOperand operand;
    operand.kind = TAC_OPERAND_CONST_INT;
    operand.as.int_value = value;
    return operand;
}

static TacOperand const_bool(int value)
{
    TacOperand operand;
    operand.kind = TAC_OPERAND_CONST_BOOL;
    operand.as.bool_value = value != 0;
    return operand;
}

static TacOperand var_op(uint32_t symbol_id)
{
    TacOperand operand;
    operand.kind = TAC_OPERAND_VARIABLE;
    operand.as.index = symbol_id;
    return operand;
}

static TacOperand temp_op(uint32_t index)
{
    TacOperand operand;
    operand.kind = TAC_OPERAND_TEMPORARY;
    operand.as.index = index;
    return operand;
}

static TacOperand label_op(uint32_t index)
{
    TacOperand operand;
    operand.kind = TAC_OPERAND_LABEL;
    operand.as.index = index;
    return operand;
}

static TacInstruction make_instr(uint32_t id, TacOpcode opcode, uint32_t line)
{
    TacInstruction instruction;
    memset(&instruction, 0, sizeof(instruction));
    instruction.instruction_id = id;
    instruction.opcode = opcode;
    instruction.span = span_of("test.mc", line, 5);
    return instruction;
}

static TacVariable make_var(uint32_t symbol_id, const char *source_name,
                            MinicType type, uint32_t scope_id, bool main_outer,
                            uint32_t line)
{
    TacVariable variable;
    variable.symbol_id = symbol_id;
    variable.source_name = source_name;
    variable.type = type;
    variable.scope_id = scope_id;
    variable.main_outer = main_outer;
    variable.declaration_span = span_of("test.mc", line, 9);
    return variable;
}

static void join_path(char *buffer, size_t size, const char *dir, const char *name)
{
    snprintf(buffer, size, "%s/%s", dir, name);
}

/*
 * 程序 1：常量赋值、二元运算到临时变量、复制到源变量、Cjmp/Jmp/Label。
 * 覆盖寄存器映射 t1→r1 与辅助寄存器从最大临时变量号 + 1 开始分配。
 */
static void test_program1(const char *work_dir)
{
    TacVariable variables[] = {
        make_var(1, "a", MINIC_TYPE_INT, 1, true, 2),
    };
    TacInstruction instructions[8];
    TacProgram tac;
    MinicType temp_types[] = {MINIC_TYPE_INT};
    TargetProgram *target = NULL;
    DiagnosticList diagnostics;
    char asm_path[512];
    char map_path[512];
    size_t i;

    memset(&diagnostics, 0, sizeof(diagnostics));

    instructions[0] = make_instr(1, TAC_INSN_CONST, 10);
    instructions[0].span.file = "test1.mc";
    instructions[0].result = var_op(1);
    instructions[0].op1 = const_int(10);

    instructions[1] = make_instr(2, TAC_INSN_BINARY, 11);
    instructions[1].span.file = "test1.mc";
    instructions[1].result = temp_op(0); /* t1 */
    instructions[1].operator = TAC_OP_ADD;
    instructions[1].op1 = var_op(1);
    instructions[1].op2 = const_int(2);

    instructions[2] = make_instr(3, TAC_INSN_COPY, 12);
    instructions[2].span.file = "test1.mc";
    instructions[2].result = var_op(1);
    instructions[2].op1 = temp_op(0);

    instructions[3] = make_instr(4, TAC_INSN_CJMP, 13);
    instructions[3].span.file = "test1.mc";
    instructions[3].op1 = temp_op(0);
    instructions[3].op2 = label_op(0); /* L1 */
    instructions[3].op3 = label_op(1); /* L2 */

    instructions[4] = make_instr(5, TAC_INSN_LABEL, 14);
    instructions[4].span.file = "test1.mc";
    instructions[4].op1 = label_op(0);

    instructions[5] = make_instr(6, TAC_INSN_JMP, 15);
    instructions[5].span.file = "test1.mc";
    instructions[5].op1 = label_op(2); /* L3 */

    instructions[6] = make_instr(7, TAC_INSN_LABEL, 16);
    instructions[6].span.file = "test1.mc";
    instructions[6].op1 = label_op(1);

    instructions[7] = make_instr(8, TAC_INSN_LABEL, 17);
    instructions[7].span.file = "test1.mc";
    instructions[7].op1 = label_op(2);

    variables[0].declaration_span.file = "test1.mc";

    memset(&tac, 0, sizeof(tac));
    tac.instructions = instructions;
    tac.instruction_count = 8;
    tac.variables = variables;
    tac.variable_count = 1;
    tac.temporary_types = temp_types;
    tac.temporary_count = 1;

    CHECK(codegen_generate_reg(&tac, NULL, &target, &diagnostics));
    CHECK(shim_count == 0);
    CHECK(target != NULL);
    if (target == NULL)
        return;

    /* .int 只包含源变量，顺序与声明一致 */
    CHECK(target->variable_decl_count == 1);
    CHECK(strcmp(target->variable_decls[0], "v1") == 0);

    /* 入口 main: 与结尾 halt */
    CHECK(target->instruction_count == 13);
    CHECK(target->instructions[0].opcode == TARGET_OP_LABEL);
    CHECK(strcmp(target->instructions[0].operands[0].text, "main") == 0);
    CHECK(target->instructions[target->instruction_count - 1].opcode ==
          TARGET_OP_HALT);

    /* movn 10, r2；store r2, [v1] */
    CHECK(target->instructions[1].opcode == TARGET_OP_MOVN);
    CHECK(target->instructions[1].operands[1].kind == TARGET_OPERAND_REG);
    CHECK(strcmp(target->instructions[1].operands[1].text, "r2") == 0);
    CHECK(target->instructions[2].opcode == TARGET_OP_STORE);
    CHECK(target->instructions[2].operands[1].kind == TARGET_OPERAND_VAR);

    /* t1 固定映射 r1，add 的目标寄存器为 r1 */
    CHECK(target->temp_reg_count == 1);
    CHECK(target->temp_regs[0].register_number == 1);
    CHECK(target->instructions[5].opcode == TARGET_OP_ADD);
    CHECK(strcmp(target->instructions[5].operands[2].text, "r1") == 0);

    /* 复制 t1 → v1 直接 store r1 */
    CHECK(target->instructions[6].opcode == TARGET_OP_STORE);
    CHECK(strcmp(target->instructions[6].operands[0].text, "r1") == 0);

    /* cjmp r1, L1, L2 */
    CHECK(target->instructions[7].opcode == TARGET_OP_CJMP);
    CHECK(strcmp(target->instructions[7].operands[1].text, "L1") == 0);
    CHECK(strcmp(target->instructions[7].operands[2].text, "L2") == 0);

    /* 指令携带 TAC 编号与源位置，供映射文件使用 */
    for (i = 1; i + 1 < target->instruction_count; i++) {
        CHECK(target->instructions[i].has_tac_id);
        CHECK(target->instructions[i].has_span);
    }

    /* 映射表：源变量带源名称与声明位置，临时变量标记 is_temporary */
    CHECK(target->variable_count == 2);
    CHECK(strcmp(target->variables[0].source_name, "a") == 0);
    CHECK(target->variables[0].main_outer);
    CHECK(target->variables[1].is_temporary);
    CHECK(strcmp(target->variables[1].ir_name, "t1") == 0);

    join_path(asm_path, sizeof(asm_path), work_dir, "program1.asm");
    join_path(map_path, sizeof(map_path), work_dir, "program1.map.json");
    CHECK(target_write_asm(target, asm_path));
    CHECK(target_write_map(target, map_path));

    target_program_destroy(target);
    free(target);
}

/*
 * 程序 2：临时变量编号存在空缺（优化删除 t2）时，辅助寄存器从最大编号 + 1
 * 开始；覆盖一元运算、目标为源变量的二元运算。
 */
static void test_program2(const char *work_dir)
{
    TacVariable variables[] = {
        make_var(1, "x", MINIC_TYPE_INT, 1, true, 2),
        make_var(2, "y", MINIC_TYPE_INT, 1, true, 3),
    };
    TacInstruction instructions[5];
    TacProgram tac;
    MinicType temp_types[] = {MINIC_TYPE_INT, MINIC_TYPE_INT, MINIC_TYPE_INT};
    TargetProgram *target = NULL;
    DiagnosticList diagnostics;
    char asm_path[512];
    char map_path[512];
    size_t i;

    memset(&diagnostics, 0, sizeof(diagnostics));

    instructions[0] = make_instr(1, TAC_INSN_CONST, 20);
    instructions[0].span.file = "test2.mc";
    instructions[0].result = var_op(1);
    instructions[0].op1 = const_int(6);

    instructions[1] = make_instr(2, TAC_INSN_BINARY, 21);
    instructions[1].span.file = "test2.mc";
    instructions[1].result = temp_op(0); /* t1 */
    instructions[1].operator = TAC_OP_MUL;
    instructions[1].op1 = var_op(1);
    instructions[1].op2 = const_int(2);

    instructions[2] = make_instr(3, TAC_INSN_BINARY, 22);
    instructions[2].span.file = "test2.mc";
    instructions[2].result = var_op(2); /* v2 */
    instructions[2].operator = TAC_OP_SUB;
    instructions[2].op1 = temp_op(0);
    instructions[2].op2 = var_op(1);

    instructions[3] = make_instr(4, TAC_INSN_UNARY, 23);
    instructions[3].span.file = "test2.mc";
    instructions[3].result = temp_op(2); /* t3 */
    instructions[3].operator = TAC_UNOP_NEG;
    instructions[3].op1 = temp_op(0);

    instructions[4] = make_instr(5, TAC_INSN_BINARY, 24);
    instructions[4].span.file = "test2.mc";
    instructions[4].result = var_op(1);
    instructions[4].operator = TAC_OP_ADD;
    instructions[4].op1 = temp_op(2);
    instructions[4].op2 = const_int(4);

    variables[0].declaration_span.file = "test2.mc";
    variables[1].declaration_span.file = "test2.mc";

    memset(&tac, 0, sizeof(tac));
    tac.instructions = instructions;
    tac.instruction_count = 5;
    tac.variables = variables;
    tac.variable_count = 2;
    tac.temporary_types = temp_types;
    tac.temporary_count = 3; /* t1..t3，其中 t2 已被优化删除 */

    CHECK(codegen_generate_reg(&tac, NULL, &target, &diagnostics));
    CHECK(shim_count == 0);
    CHECK(target != NULL);
    if (target == NULL)
        return;

    /* 最大临时编号为 t3 → 辅助寄存器从 r4 开始 */
    CHECK(target->variable_decl_count == 2);
    CHECK(strcmp(target->variable_decls[0], "v1") == 0);
    CHECK(strcmp(target->variable_decls[1], "v2") == 0);

    /* neg r1, r3：t3 的目标寄存器是 r3 */
    {
        size_t neg_index = 0;
        bool found_neg = false;
        for (i = 0; i < target->instruction_count; i++) {
            if (target->instructions[i].opcode == TARGET_OP_NEG) {
                neg_index = i;
                found_neg = true;
            }
        }
        CHECK(found_neg);
        CHECK(strcmp(target->instructions[neg_index].operands[0].text, "r1") == 0);
        CHECK(strcmp(target->instructions[neg_index].operands[1].text, "r3") == 0);
    }

    /* 寄存器映射表包含 t1→r1、t2→r2（空缺保留）与 t3→r3 */
    CHECK(target->temp_reg_count == 3);
    CHECK(target->temp_regs[0].register_number == 1);
    CHECK(target->temp_regs[1].register_number == 2);
    CHECK(target->temp_regs[2].register_number == 3);

    /* 目标为源变量的二元运算：先算到辅助寄存器再 store */
    {
        size_t sub_index = 0;
        bool found = false;
        for (i = 0; i < target->instruction_count; i++) {
            if (target->instructions[i].opcode == TARGET_OP_SUB) {
                sub_index = i;
                found = true;
            }
        }
        CHECK(found);
        CHECK(target->instructions[sub_index + 1].opcode == TARGET_OP_STORE);
        CHECK(strcmp(target->instructions[sub_index + 1].operands[1].text, "v2") ==
              0);
    }

    join_path(asm_path, sizeof(asm_path), work_dir, "program2.asm");
    join_path(map_path, sizeof(map_path), work_dir, "program2.map.json");
    CHECK(target_write_asm(target, asm_path));
    CHECK(target_write_map(target, map_path));

    target_program_destroy(target);
    free(target);
}

/* 布尔常量赋值为 movn 1；REG_BACKEND 元数据正确。 */
static void test_bool_constant_and_backend_metadata(void)
{
    TacVariable variables[] = {
        make_var(1, "flag", MINIC_TYPE_BOOL, 1, true, 2),
    };
    TacInstruction instructions[1];
    TacProgram tac;
    TargetProgram *target = NULL;
    DiagnosticList diagnostics;

    memset(&diagnostics, 0, sizeof(diagnostics));

    instructions[0] = make_instr(1, TAC_INSN_CONST, 30);
    instructions[0].span.file = "test3.mc";
    instructions[0].result = var_op(1);
    instructions[0].op1 = const_bool(1);

    variables[0].declaration_span.file = "test3.mc";

    memset(&tac, 0, sizeof(tac));
    tac.instructions = instructions;
    tac.instruction_count = 1;
    tac.variables = variables;
    tac.variable_count = 1;
    tac.temporary_types = NULL;
    tac.temporary_count = 0;

    CHECK(strcmp(REG_BACKEND.target_name, "cminus-reg-v1") == 0);
    CHECK(REG_BACKEND.generate != NULL);
    CHECK(codegen_generate_reg(&tac, NULL, &target, &diagnostics));
    CHECK(shim_count == 0);
    CHECK(target != NULL);
    if (target == NULL)
        return;

    CHECK(target->instructions[1].opcode == TARGET_OP_MOVN);
    CHECK(target->instructions[1].operands[0].kind == TARGET_OPERAND_IMM);
    CHECK(target->instructions[1].operands[0].immediate == 1);
    CHECK(target->instructions[2].opcode == TARGET_OP_STORE);

    /* 变量映射表携带类型与 main 最外层标记 */
    CHECK(target->variable_count == 1);
    CHECK(strcmp(target->variables[0].type_name, "bool") == 0);
    CHECK(target->variables[0].main_outer);

    target_program_destroy(target);
    free(target);
}

/* 程序 3：字节控制台与内存访问指令 readb/writeb/mload/mstore 及
 * printi/printb 的映射、操作数物化与 TAC/源位置标注。 */
static void test_program3(const char *work_dir)
{
    TacVariable variables[] = {
        make_var(1, "a", MINIC_TYPE_INT, 1, true, 2),
    };
    TacInstruction instructions[8];
    TacProgram tac;
    MinicType temp_types[] = {MINIC_TYPE_INT, MINIC_TYPE_INT, MINIC_TYPE_INT};
    TargetProgram *target = NULL;
    DiagnosticList diagnostics;
    char asm_path[512];
    char map_path[512];
    size_t i;

    memset(&diagnostics, 0, sizeof(diagnostics));

    instructions[0] = make_instr(1, TAC_INSN_CONST, 10);
    instructions[0].span.file = "test3.mc";
    instructions[0].result = var_op(1);
    instructions[0].op1 = const_int(6);

    instructions[1] = make_instr(2, TAC_INSN_READ_BYTE, 11);
    instructions[1].span.file = "test3.mc";
    instructions[1].result = temp_op(0); /* t1 */

    instructions[2] = make_instr(3, TAC_INSN_WRITE_BYTE, 12);
    instructions[2].span.file = "test3.mc";
    instructions[2].op1 = temp_op(0);

    instructions[3] = make_instr(4, TAC_INSN_LOAD_MEM, 13);
    instructions[3].span.file = "test3.mc";
    instructions[3].op1 = const_int(4);
    instructions[3].result = temp_op(1); /* t2 */

    instructions[4] = make_instr(5, TAC_INSN_BINARY, 14);
    instructions[4].span.file = "test3.mc";
    instructions[4].result = temp_op(2); /* t3 */
    instructions[4].operator = TAC_OP_ADD;
    instructions[4].op1 = temp_op(1);
    instructions[4].op2 = var_op(1);

    instructions[5] = make_instr(6, TAC_INSN_STORE_MEM, 15);
    instructions[5].span.file = "test3.mc";
    instructions[5].op1 = const_int(4);
    instructions[5].op2 = temp_op(2);

    instructions[6] = make_instr(7, TAC_INSN_PRINT_INT, 16);
    instructions[6].span.file = "test3.mc";
    instructions[6].op1 = temp_op(2);

    instructions[7] = make_instr(8, TAC_INSN_PRINT_BOOL, 17);
    instructions[7].span.file = "test3.mc";
    instructions[7].op1 = const_bool(1);

    variables[0].declaration_span.file = "test3.mc";

    memset(&tac, 0, sizeof(tac));
    tac.instructions = instructions;
    tac.instruction_count = 8;
    tac.variables = variables;
    tac.variable_count = 1;
    tac.temporary_types = temp_types;
    tac.temporary_count = 3;

    CHECK(codegen_generate_reg(&tac, NULL, &target, &diagnostics));
    CHECK(shim_count == 0);
    CHECK(target != NULL);
    if (target == NULL)
        return;

    CHECK(target->instruction_count == 15);
    CHECK(target->instructions[0].opcode == TARGET_OP_LABEL);
    CHECK(target->instructions[target->instruction_count - 1].opcode ==
          TARGET_OP_HALT);

    /* readb r1（t1 固定寄存器）与 writeb r1 */
    CHECK(target->instructions[3].opcode == TARGET_OP_READB);
    CHECK(strcmp(target->instructions[3].operands[0].text, "r1") == 0);
    CHECK(target->instructions[4].opcode == TARGET_OP_WRITEB);
    CHECK(strcmp(target->instructions[4].operands[0].text, "r1") == 0);

    /* 常量地址 4 物化到辅助寄存器 r4 后 mload r4, r2 */
    {
        size_t mload_index = 0;
        bool found_mload = false;
        for (i = 0; i < target->instruction_count; i++) {
            if (target->instructions[i].opcode == TARGET_OP_MLOAD) {
                mload_index = i;
                found_mload = true;
            }
        }
        CHECK(found_mload);
        CHECK(strcmp(target->instructions[mload_index].operands[0].text, "r4") == 0);
        CHECK(strcmp(target->instructions[mload_index].operands[1].text, "r2") == 0);
    }

    /* mstore r3, r4：值寄存器在前、地址寄存器在后 */
    {
        size_t mstore_index = 0;
        bool found_mstore = false;
        for (i = 0; i < target->instruction_count; i++) {
            if (target->instructions[i].opcode == TARGET_OP_MSTORE) {
                mstore_index = i;
                found_mstore = true;
            }
        }
        CHECK(found_mstore);
        CHECK(strcmp(target->instructions[mstore_index].operands[0].text, "r3") == 0);
        CHECK(strcmp(target->instructions[mstore_index].operands[1].text, "r4") == 0);
    }

    /* printi r3；printb 的常量物化为 movn 1, r4 后 printb r4 */
    {
        size_t printi_index = 0, printb_index = 0;
        bool found_printi = false, found_printb = false;
        for (i = 0; i < target->instruction_count; i++) {
            if (target->instructions[i].opcode == TARGET_OP_PRINTI) {
                printi_index = i;
                found_printi = true;
            }
            if (target->instructions[i].opcode == TARGET_OP_PRINTB) {
                printb_index = i;
                found_printb = true;
            }
        }
        CHECK(found_printi && found_printb);
        CHECK(strcmp(target->instructions[printi_index].operands[0].text, "r3") == 0);
        CHECK(target->instructions[printb_index - 1].opcode == TARGET_OP_MOVN);
        CHECK(strcmp(target->instructions[printb_index].operands[0].text, "r4") == 0);
    }

    /* 每条目标指令携带 TAC 编号与源位置 */
    for (i = 1; i + 1 < target->instruction_count; i++) {
        CHECK(target->instructions[i].has_tac_id);
        CHECK(target->instructions[i].has_span);
    }

    join_path(asm_path, sizeof(asm_path), work_dir, "program3.asm");
    join_path(map_path, sizeof(map_path), work_dir, "program3.map.json");
    CHECK(target_write_asm(target, asm_path));
    CHECK(target_write_map(target, map_path));

    target_program_destroy(target);
    free(target);
}

static void test_long_identifier_not_truncated(void)
{
    const char *long_name =
        "very_long_identifier_name_that_exceeds_sixty_four_bytes_without_truncation_01";
    TacVariable variables[] = {
        make_var(1, long_name, MINIC_TYPE_INT, 1, true, 2),
    };
    TacInstruction instructions[1];
    TacProgram tac;
    TargetProgram *target = NULL;
    DiagnosticList diagnostics;

    memset(&diagnostics, 0, sizeof(diagnostics));
    instructions[0] = make_instr(1, TAC_INSN_CONST, 2);
    instructions[0].span.file = "long_id.mc";
    instructions[0].result = var_op(1);
    instructions[0].op1 = const_int(42);
    variables[0].declaration_span.file = "long_id.mc";

    memset(&tac, 0, sizeof(tac));
    tac.instructions = instructions;
    tac.instruction_count = 1;
    tac.variables = variables;
    tac.variable_count = 1;

    CHECK(codegen_generate_reg(&tac, NULL, &target, &diagnostics));
    CHECK(target != NULL);
    if (target != NULL) {
        CHECK(target->variable_count == 1);
        CHECK(strcmp(target->variables[0].source_name, long_name) == 0);
        target_program_destroy(target);
        free(target);
    }
}

int main(int argc, char **argv)
{
    const char *work_dir = argc > 1 ? argv[1] : ".";
    test_program1(work_dir);
    test_program2(work_dir);
    test_bool_constant_and_backend_metadata();
    test_program3(work_dir);
    test_long_identifier_not_truncated();
    printf("codegen unit tests: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
