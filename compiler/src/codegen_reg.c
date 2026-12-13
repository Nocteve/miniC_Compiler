/*
 * MiniC 寄存器目标代码生成器：TacProgram → TargetProgram（cminus-reg-v1）。
 *
 * 翻译规则依据 docs/寄存器目标指令集与虚拟机规格说明书.md 第 6 章：
 *   - 临时变量 ti 固定占用虚拟寄存器 ri（映射全程序唯一，
 *     编号 = TAC 操作数 as.index + 1）
 *   - 常量操作数与源变量操作数先进入辅助寄存器再参与运算；辅助寄存器
 *     编号从 temporary_count + 1 开始，按 TAC 指令逐个分配，输出确定、
 *     可回归测试
 *   - 对源变量的赋值：临时变量/常量直接 store，源变量先 load 再 store；
 *     目标为源变量的运算先算到辅助寄存器再 store
 *   - Cjmp/Jmp/Label 直接映射到 cjmp/jmp/标号行
 *   - 程序入口生成 main: 标号，末尾生成 halt
 *
 * 只依赖 C 标准库与 minic/tac.h、minic/diagnostic.h 接口；
 * TargetProgram 使用 malloc 动态数组管理，调用方通过
 * target_program_destroy 统一释放。
 */

#include "minic/codegen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* 名称派生（与 tac_operand_to_string 的约定一致）                      */
/* ------------------------------------------------------------------ */

static void format_variable_name(char *buffer, size_t size, uint32_t symbol_id)
{
    snprintf(buffer, size, "v%u", symbol_id);
}

static void format_temp_name(char *buffer, size_t size, uint32_t index)
{
    snprintf(buffer, size, "t%u", index + 1);
}

static void format_label_name(char *buffer, size_t size, uint32_t index)
{
    snprintf(buffer, size, "L%u", index + 1);
}

static const char *minic_type_text(MinicType type)
{
    switch (type) {
    case MINIC_TYPE_BOOL:
        return "bool";
    case MINIC_TYPE_INT:
        return "int";
    default:
        return "int";
    }
}

/* ------------------------------------------------------------------ */
/* 诊断                                                                 */
/* ------------------------------------------------------------------ */

static bool report_diag(DiagnosticList *diagnostics, DiagnosticStage stage,
                        const SourceSpan *span, const char *message)
{
    if (diagnostics == NULL)
        return false;
    if (span != NULL)
        return diag_report(diagnostics, stage, *span, "%s", message);
    {
        SourceSpan empty;
        memset(&empty, 0, sizeof(empty));
        return diag_report(diagnostics, stage, empty, "%s", message);
    }
}

/* ------------------------------------------------------------------ */
/* TargetProgram 动态数组管理                                           */
/* ------------------------------------------------------------------ */

static char *dup_string(const char *text)
{
    size_t length;
    char *copy;
    if (text == NULL)
        text = "";
    length = strlen(text);
    copy = (char *)malloc(length + 1);
    if (copy != NULL)
        memcpy(copy, text, length + 1);
    return copy;
}

void target_program_init(TargetProgram *program)
{
    if (program == NULL)
        return;
    memset(program, 0, sizeof(*program));
    snprintf(program->target_name, sizeof(program->target_name), "%s", TARGET_NAME);
    program->source_file = NULL;
}

void target_program_destroy(TargetProgram *program)
{
    size_t i;
    if (program == NULL)
        return;
    free(program->source_file);
    for (i = 0; i < program->variable_decl_count; i++)
        free(program->variable_decls[i]);
    free(program->variable_decls);
    free(program->instructions);
    for (i = 0; i < program->variable_count; i++)
        free(program->variables[i].source_name);
    free(program->variables);
    free(program->temp_regs);
    target_program_init(program);
}

static bool append_variable_decl(TargetProgram *program, const char *name)
{
    char **grown;
    char *copy;
    if (program->variable_decl_count == program->variable_decl_capacity) {
        size_t capacity = program->variable_decl_capacity == 0
                              ? 16
                              : program->variable_decl_capacity * 2;
        grown = (char **)realloc(program->variable_decls, capacity * sizeof(char *));
        if (grown == NULL)
            return false;
        program->variable_decls = grown;
        program->variable_decl_capacity = capacity;
    }
    copy = dup_string(name);
    if (copy == NULL)
        return false;
    program->variable_decls[program->variable_decl_count++] = copy;
    return true;
}

static TargetInstruction *append_instruction(TargetProgram *program)
{
    TargetInstruction *grown;
    if (program->instruction_count == program->instruction_capacity) {
        size_t capacity = program->instruction_capacity == 0
                              ? 64
                              : program->instruction_capacity * 2;
        grown = (TargetInstruction *)realloc(
            program->instructions, capacity * sizeof(TargetInstruction));
        if (grown == NULL)
            return NULL;
        program->instructions = grown;
        program->instruction_capacity = capacity;
    }
    return &program->instructions[program->instruction_count++];
}

static bool append_variable_info(TargetProgram *program, const char *ir_name,
                                 const char *source_name, MinicType type,
                                 int scope_id, bool is_temporary,
                                 bool main_outer, const SourceSpan *decl_span)
{
    TargetVariableInfo *grown;
    TargetVariableInfo *slot;
    if (program->variable_count == program->variable_capacity) {
        size_t capacity =
            program->variable_capacity == 0 ? 16 : program->variable_capacity * 2;
        grown = (TargetVariableInfo *)realloc(
            program->variables, capacity * sizeof(TargetVariableInfo));
        if (grown == NULL)
            return false;
        program->variables = grown;
        program->variable_capacity = capacity;
    }
    slot = &program->variables[program->variable_count];
    memset(slot, 0, sizeof(*slot));
    snprintf(slot->ir_name, sizeof(slot->ir_name), "%s", ir_name);
    slot->source_name = dup_string(source_name != NULL ? source_name : "");
    if (slot->source_name == NULL)
        return false;
    snprintf(slot->type_name, sizeof(slot->type_name), "%s", minic_type_text(type));
    slot->scope_id = scope_id;
    slot->main_outer = main_outer;
    slot->is_temporary = is_temporary;
    if (decl_span != NULL) {
        slot->declaration_span = *decl_span;
        slot->has_declaration_span = true;
    }
    program->variable_count++;
    return true;
}

static bool append_temp_reg(TargetProgram *program, const char *temp_name,
                            uint32_t register_number)
{
    TargetTempReg *grown;
    TargetTempReg *slot;
    if (program->temp_reg_count == program->temp_reg_capacity) {
        size_t capacity = program->temp_reg_capacity == 0
                              ? 16
                              : program->temp_reg_capacity * 2;
        grown = (TargetTempReg *)realloc(
            program->temp_regs, capacity * sizeof(TargetTempReg));
        if (grown == NULL)
            return false;
        program->temp_regs = grown;
        program->temp_reg_capacity = capacity;
    }
    slot = &program->temp_regs[program->temp_reg_count++];
    snprintf(slot->temp_name, sizeof(slot->temp_name), "%s", temp_name);
    slot->register_number = register_number;
    return true;
}

/* ------------------------------------------------------------------ */
/* 操作数构造                                                           */
/* ------------------------------------------------------------------ */

static TargetOperand make_reg_operand(uint32_t number)
{
    TargetOperand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = TARGET_OPERAND_REG;
    snprintf(operand.text, sizeof(operand.text), "r%u", number);
    return operand;
}

static TargetOperand make_var_operand(const char *name)
{
    TargetOperand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = TARGET_OPERAND_VAR;
    snprintf(operand.text, sizeof(operand.text), "%s", name != NULL ? name : "");
    return operand;
}

static TargetOperand make_imm_operand(int32_t value)
{
    TargetOperand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = TARGET_OPERAND_IMM;
    operand.immediate = value;
    snprintf(operand.text, sizeof(operand.text), "%d", value);
    return operand;
}

static TargetOperand make_label_operand(const char *name)
{
    TargetOperand operand;
    memset(&operand, 0, sizeof(operand));
    operand.kind = TARGET_OPERAND_LABEL;
    snprintf(operand.text, sizeof(operand.text), "%s", name != NULL ? name : "");
    return operand;
}

/*
 * 向程序追加一条目标指令。
 * tac_id < 0 表示该指令没有对应 TAC 指令（main: 与 halt）。
 */
static bool emit(TargetProgram *program, TargetOpcode opcode,
                 const TargetOperand *operands, int operand_count,
                 int64_t tac_id, const SourceSpan *span)
{
    TargetInstruction *instruction = append_instruction(program);
    int i;
    if (instruction == NULL)
        return false;
    memset(instruction, 0, sizeof(*instruction));
    instruction->opcode = opcode;
    instruction->operand_count = operand_count;
    for (i = 0; i < operand_count && i < TARGET_MAX_OPERANDS; i++)
        instruction->operands[i] = operands[i];
    if (tac_id >= 0) {
        instruction->tac_id = (uint32_t)tac_id;
        instruction->has_tac_id = true;
    }
    if (span != NULL && span->line > 0) {
        instruction->span = *span;
        instruction->has_span = true;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* 寄存器分配                                                           */
/* ------------------------------------------------------------------ */

/*
 * 代码生成过程中的寄存器分配器：
 *   base 为辅助寄存器起始编号（最大临时变量编号 + 1）；
 *   每条 TAC 指令开始时重置 next，保证同一指令内确定分配。
 */
typedef struct {
    uint32_t base;
    uint32_t next;
} RegAllocator;

static uint32_t alloc_aux_reg(RegAllocator *allocator)
{
    return allocator->next++;
}

/*
 * 将 TAC 值操作数装入寄存器并返回寄存器号：
 *   临时变量 → 其固定寄存器 r(index+1)（不产生指令）；
 *   源变量   → 申请辅助寄存器并生成 load [vN], r；
 *   常量     → 申请辅助寄存器并生成 movn n, r（bool 转为 0/1）。
 */
static bool materialize_operand(RegAllocator *allocator, TargetProgram *program,
                                const TacOperand *operand, uint32_t *out_reg,
                                int64_t tac_id, const SourceSpan *span,
                                DiagnosticList *diagnostics)
{
    switch (operand->kind) {
    case TAC_OPERAND_TEMPORARY:
        *out_reg = operand->as.index + 1;
        return true;
    case TAC_OPERAND_VARIABLE: {
        uint32_t reg = alloc_aux_reg(allocator);
        char name[TARGET_TEXT_LEN];
        TargetOperand ops[2];
        format_variable_name(name, sizeof(name), operand->as.index);
        ops[0] = make_var_operand(name);
        ops[1] = make_reg_operand(reg);
        *out_reg = reg;
        return emit(program, TARGET_OP_LOAD, ops, 2, tac_id, span);
    }
    case TAC_OPERAND_CONST_INT:
    case TAC_OPERAND_CONST_BOOL: {
        uint32_t reg = alloc_aux_reg(allocator);
        int32_t value = operand->kind == TAC_OPERAND_CONST_BOOL
                            ? (operand->as.bool_value ? 1 : 0)
                            : operand->as.int_value;
        TargetOperand ops[2];
        ops[0] = make_imm_operand(value);
        ops[1] = make_reg_operand(reg);
        *out_reg = reg;
        return emit(program, TARGET_OP_MOVN, ops, 2, tac_id, span);
    }
    default:
        report_diag(diagnostics, DIAG_INTERNAL, span,
                    "unsupported TAC operand kind in code generation");
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* TAC 指令翻译                                                         */
/* ------------------------------------------------------------------ */

static TargetOpcode binary_target_opcode(TacBinaryOp op, bool *ok)
{
    *ok = true;
    switch (op) {
    case TAC_OP_ADD: return TARGET_OP_ADD;
    case TAC_OP_SUB: return TARGET_OP_SUB;
    case TAC_OP_MUL: return TARGET_OP_TIMES;
    case TAC_OP_DIV: return TARGET_OP_DIV;
    case TAC_OP_LT:  return TARGET_OP_LT;
    case TAC_OP_GT:  return TARGET_OP_GT;
    case TAC_OP_LE:  return TARGET_OP_LE;
    case TAC_OP_GE:  return TARGET_OP_GE;
    case TAC_OP_EQ:  return TARGET_OP_EQ;
    case TAC_OP_NE:  return TARGET_OP_NE;
    default:
        *ok = false;
        return TARGET_OP_HALT;
    }
}

static bool destination_is_temp(const TacOperand *result)
{
    return result->kind == TAC_OPERAND_TEMPORARY;
}

static bool translate_assign_const(RegAllocator *allocator, TargetProgram *program,
                                   const TacInstruction *instruction,
                                   DiagnosticList *diagnostics)
{
    const TacOperand *result = &instruction->result;
    const TacOperand *value = &instruction->op1;
    int64_t tac_id = (int64_t)instruction->instruction_id;
    int32_t const_value;
    TargetOperand ops[2];

    if (value->kind == TAC_OPERAND_CONST_BOOL)
        const_value = value->as.bool_value ? 1 : 0;
    else if (value->kind == TAC_OPERAND_CONST_INT)
        const_value = value->as.int_value;
    else {
        report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                    "constant assignment source is not a constant");
        return false;
    }

    if (destination_is_temp(result)) {
        uint32_t reg = result->as.index + 1;
        ops[0] = make_imm_operand(const_value);
        ops[1] = make_reg_operand(reg);
        return emit(program, TARGET_OP_MOVN, ops, 2, tac_id, &instruction->span);
    }

    if (result->kind == TAC_OPERAND_VARIABLE) {
        uint32_t reg = alloc_aux_reg(allocator);
        char name[TARGET_TEXT_LEN];
        format_variable_name(name, sizeof(name), result->as.index);
        ops[0] = make_imm_operand(const_value);
        ops[1] = make_reg_operand(reg);
        if (!emit(program, TARGET_OP_MOVN, ops, 2, tac_id, &instruction->span))
            return false;
        ops[0] = make_reg_operand(reg);
        ops[1] = make_var_operand(name);
        return emit(program, TARGET_OP_STORE, ops, 2, tac_id, &instruction->span);
    }

    report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                "constant assignment result is neither variable nor temporary");
    return false;
}

static bool translate_assign_copy(RegAllocator *allocator, TargetProgram *program,
                                  const TacInstruction *instruction,
                                  DiagnosticList *diagnostics)
{
    const TacOperand *result = &instruction->result;
    const TacOperand *source = &instruction->op1;
    int64_t tac_id = (int64_t)instruction->instruction_id;
    TargetOperand ops[2];

    if (destination_is_temp(result)) {
        uint32_t dest = result->as.index + 1;
        uint32_t src;
        if (!materialize_operand(allocator, program, source, &src, tac_id,
                                 &instruction->span, diagnostics))
            return false;
        if (src == dest)
            return true; /* t = t 无需指令 */
        ops[0] = make_reg_operand(src);
        ops[1] = make_reg_operand(dest);
        return emit(program, TARGET_OP_MOV, ops, 2, tac_id, &instruction->span);
    }

    if (result->kind == TAC_OPERAND_VARIABLE) {
        uint32_t src;
        char name[TARGET_TEXT_LEN];
        format_variable_name(name, sizeof(name), result->as.index);
        if (!materialize_operand(allocator, program, source, &src, tac_id,
                                 &instruction->span, diagnostics))
            return false;
        ops[0] = make_reg_operand(src);
        ops[1] = make_var_operand(name);
        return emit(program, TARGET_OP_STORE, ops, 2, tac_id, &instruction->span);
    }

    report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                "copy assignment result is neither variable nor temporary");
    return false;
}

static bool translate_assign_binop(RegAllocator *allocator, TargetProgram *program,
                                   const TacInstruction *instruction,
                                   DiagnosticList *diagnostics)
{
    bool ok;
    TargetOpcode opcode =
        binary_target_opcode((TacBinaryOp)instruction->operator, &ok);
    const TacOperand *result = &instruction->result;
    int64_t tac_id = (int64_t)instruction->instruction_id;
    uint32_t left_reg, right_reg, dest_reg;
    TargetOperand ops[3];

    if (!ok) {
        report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                    "unsupported TAC binary operator in code generation");
        return false;
    }
    if (!materialize_operand(allocator, program, &instruction->op1, &left_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;
    if (!materialize_operand(allocator, program, &instruction->op2, &right_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;

    if (destination_is_temp(result)) {
        dest_reg = result->as.index + 1;
    } else if (result->kind == TAC_OPERAND_VARIABLE) {
        dest_reg = alloc_aux_reg(allocator);
    } else {
        report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                    "binary assignment result is neither variable nor temporary");
        return false;
    }

    ops[0] = make_reg_operand(left_reg);
    ops[1] = make_reg_operand(right_reg);
    ops[2] = make_reg_operand(dest_reg);
    if (!emit(program, opcode, ops, 3, tac_id, &instruction->span))
        return false;

    if (result->kind == TAC_OPERAND_VARIABLE) {
        TargetOperand store_ops[2];
        char name[TARGET_TEXT_LEN];
        format_variable_name(name, sizeof(name), result->as.index);
        store_ops[0] = make_reg_operand(dest_reg);
        store_ops[1] = make_var_operand(name);
        return emit(program, TARGET_OP_STORE, store_ops, 2, tac_id,
                    &instruction->span);
    }
    return true;
}

static bool translate_assign_unop(RegAllocator *allocator, TargetProgram *program,
                                  const TacInstruction *instruction,
                                  DiagnosticList *diagnostics)
{
    TargetOpcode opcode;
    const TacOperand *result = &instruction->result;
    int64_t tac_id = (int64_t)instruction->instruction_id;
    uint32_t src_reg, dest_reg;
    TargetOperand ops[2];

    switch ((TacUnaryOp)instruction->operator) {
    case TAC_UNOP_NEG: opcode = TARGET_OP_NEG; break;
    case TAC_UNOP_NOT: opcode = TARGET_OP_NOT; break;
    default:
        report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                    "unsupported TAC unary operator in code generation");
        return false;
    }

    if (!materialize_operand(allocator, program, &instruction->op1, &src_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;

    if (destination_is_temp(result)) {
        dest_reg = result->as.index + 1;
    } else if (result->kind == TAC_OPERAND_VARIABLE) {
        dest_reg = alloc_aux_reg(allocator);
    } else {
        report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                    "unary assignment result is neither variable nor temporary");
        return false;
    }

    ops[0] = make_reg_operand(src_reg);
    ops[1] = make_reg_operand(dest_reg);
    if (!emit(program, opcode, ops, 2, tac_id, &instruction->span))
        return false;

    if (result->kind == TAC_OPERAND_VARIABLE) {
        TargetOperand store_ops[2];
        char name[TARGET_TEXT_LEN];
        format_variable_name(name, sizeof(name), result->as.index);
        store_ops[0] = make_reg_operand(dest_reg);
        store_ops[1] = make_var_operand(name);
        return emit(program, TARGET_OP_STORE, store_ops, 2, tac_id,
                    &instruction->span);
    }
    return true;
}

static bool translate_cjmp(RegAllocator *allocator, TargetProgram *program,
                           const TacInstruction *instruction,
                           DiagnosticList *diagnostics)
{
    int64_t tac_id = (int64_t)instruction->instruction_id;
    uint32_t cond_reg;
    char true_name[TARGET_TEXT_LEN], false_name[TARGET_TEXT_LEN];
    TargetOperand ops[3];

    if (!materialize_operand(allocator, program, &instruction->op1, &cond_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;
    format_label_name(true_name, sizeof(true_name), instruction->op2.as.index);
    format_label_name(false_name, sizeof(false_name), instruction->op3.as.index);
    ops[0] = make_reg_operand(cond_reg);
    ops[1] = make_label_operand(true_name);
    ops[2] = make_label_operand(false_name);
    return emit(program, TARGET_OP_CJMP, ops, 3, tac_id, &instruction->span);
}

/*
 * 单操作数副作用指令（WriteByte/PrintInt/PrintBool）：
 * 操作数物化到寄存器后发出对应目标指令。
 */
static bool translate_unary_effect(RegAllocator *allocator, TargetProgram *program,
                                   const TacInstruction *instruction,
                                   TargetOpcode opcode,
                                   DiagnosticList *diagnostics)
{
    int64_t tac_id = (int64_t)instruction->instruction_id;
    uint32_t src_reg;
    TargetOperand ops[1];

    if (!materialize_operand(allocator, program, &instruction->op1, &src_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;
    ops[0] = make_reg_operand(src_reg);
    return emit(program, opcode, ops, 1, tac_id, &instruction->span);
}

/* ReadByte：结果为临时变量时直接写入其固定寄存器；为源变量时先入辅助寄存器再 store。 */
static bool translate_read_byte(RegAllocator *allocator, TargetProgram *program,
                                const TacInstruction *instruction,
                                DiagnosticList *diagnostics)
{
    int64_t tac_id = (int64_t)instruction->instruction_id;
    const TacOperand *result = &instruction->result;
    TargetOperand ops[1];

    if (destination_is_temp(result)) {
        ops[0] = make_reg_operand(result->as.index + 1);
        return emit(program, TARGET_OP_READB, ops, 1, tac_id,
                    &instruction->span);
    }
    if (result->kind == TAC_OPERAND_VARIABLE) {
        uint32_t reg = alloc_aux_reg(allocator);
        char name[TARGET_TEXT_LEN];
        TargetOperand store_ops[2];
        format_variable_name(name, sizeof(name), result->as.index);
        ops[0] = make_reg_operand(reg);
        if (!emit(program, TARGET_OP_READB, ops, 1, tac_id, &instruction->span))
            return false;
        store_ops[0] = make_reg_operand(reg);
        store_ops[1] = make_var_operand(name);
        return emit(program, TARGET_OP_STORE, store_ops, 2, tac_id,
                    &instruction->span);
    }
    report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                "read byte result is neither variable nor temporary");
    return false;
}

/* LoadMem a, x：地址物化后执行 mload rAddr, rDst。 */
static bool translate_load_mem(RegAllocator *allocator, TargetProgram *program,
                               const TacInstruction *instruction,
                               DiagnosticList *diagnostics)
{
    int64_t tac_id = (int64_t)instruction->instruction_id;
    const TacOperand *result = &instruction->result;
    uint32_t addr_reg, dest_reg;
    TargetOperand ops[2];

    if (!materialize_operand(allocator, program, &instruction->op1, &addr_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;

    if (destination_is_temp(result)) {
        dest_reg = result->as.index + 1;
    } else if (result->kind == TAC_OPERAND_VARIABLE) {
        dest_reg = alloc_aux_reg(allocator);
    } else {
        report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                    "load memory result is neither variable nor temporary");
        return false;
    }

    ops[0] = make_reg_operand(addr_reg);
    ops[1] = make_reg_operand(dest_reg);
    if (!emit(program, TARGET_OP_MLOAD, ops, 2, tac_id, &instruction->span))
        return false;

    if (result->kind == TAC_OPERAND_VARIABLE) {
        TargetOperand store_ops[2];
        char name[TARGET_TEXT_LEN];
        format_variable_name(name, sizeof(name), result->as.index);
        store_ops[0] = make_reg_operand(dest_reg);
        store_ops[1] = make_var_operand(name);
        return emit(program, TARGET_OP_STORE, store_ops, 2, tac_id,
                    &instruction->span);
    }
    return true;
}

/* StoreMem a, x：地址与值分别物化，发出 mstore rValue, rAddr。 */
static bool translate_store_mem(RegAllocator *allocator, TargetProgram *program,
                                const TacInstruction *instruction,
                                DiagnosticList *diagnostics)
{
    int64_t tac_id = (int64_t)instruction->instruction_id;
    uint32_t addr_reg, value_reg;
    TargetOperand ops[2];

    if (!materialize_operand(allocator, program, &instruction->op1, &addr_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;
    if (!materialize_operand(allocator, program, &instruction->op2, &value_reg,
                             tac_id, &instruction->span, diagnostics))
        return false;
    ops[0] = make_reg_operand(value_reg);
    ops[1] = make_reg_operand(addr_reg);
    return emit(program, TARGET_OP_MSTORE, ops, 2, tac_id, &instruction->span);
}

static bool translate_instruction(RegAllocator *allocator, TargetProgram *program,
                                  const TacInstruction *instruction,
                                  DiagnosticList *diagnostics)
{
    int64_t tac_id = (int64_t)instruction->instruction_id;
    char label_name[TARGET_TEXT_LEN];
    TargetOperand ops[1];

    allocator->next = allocator->base; /* 每条 TAC 指令独立分配辅助寄存器 */

    switch (instruction->opcode) {
    case TAC_INSN_CONST:
        return translate_assign_const(allocator, program, instruction, diagnostics);
    case TAC_INSN_BINARY:
        return translate_assign_binop(allocator, program, instruction, diagnostics);
    case TAC_INSN_UNARY:
        return translate_assign_unop(allocator, program, instruction, diagnostics);
    case TAC_INSN_COPY:
        return translate_assign_copy(allocator, program, instruction, diagnostics);
    case TAC_INSN_CJMP:
        return translate_cjmp(allocator, program, instruction, diagnostics);
    case TAC_INSN_JMP:
        format_label_name(label_name, sizeof(label_name), instruction->op1.as.index);
        ops[0] = make_label_operand(label_name);
        return emit(program, TARGET_OP_JMP, ops, 1, tac_id, &instruction->span);
    case TAC_INSN_LABEL:
        format_label_name(label_name, sizeof(label_name), instruction->op1.as.index);
        ops[0] = make_label_operand(label_name);
        return emit(program, TARGET_OP_LABEL, ops, 1, tac_id, &instruction->span);
    case TAC_INSN_READ_BYTE:
        return translate_read_byte(allocator, program, instruction, diagnostics);
    case TAC_INSN_WRITE_BYTE:
        return translate_unary_effect(allocator, program, instruction,
                                      TARGET_OP_WRITEB, diagnostics);
    case TAC_INSN_LOAD_MEM:
        return translate_load_mem(allocator, program, instruction, diagnostics);
    case TAC_INSN_STORE_MEM:
        return translate_store_mem(allocator, program, instruction, diagnostics);
    case TAC_INSN_PRINT_INT:
        return translate_unary_effect(allocator, program, instruction,
                                      TARGET_OP_PRINTI, diagnostics);
    case TAC_INSN_PRINT_BOOL:
        return translate_unary_effect(allocator, program, instruction,
                                      TARGET_OP_PRINTB, diagnostics);
    default:
        report_diag(diagnostics, DIAG_INTERNAL, &instruction->span,
                    "unsupported TAC opcode in code generation");
        return false;
    }
}

/* ------------------------------------------------------------------ */
/* 后端入口                                                             */
/* ------------------------------------------------------------------ */

/* 指令中引用的最大临时变量编号（t1 编号为 1）。 */
static uint32_t max_temp_number(const TacProgram *tac)
{
    uint32_t max_number = (uint32_t)tac->temporary_count;
    size_t i;
    for (i = 0; i < tac->instruction_count; i++) {
        const TacInstruction *instruction = &tac->instructions[i];
        const TacOperand *operands[] = {
            &instruction->op1, &instruction->op2, &instruction->op3,
            &instruction->result,
        };
        int j;
        for (j = 0; j < 4; j++) {
            if (operands[j]->kind == TAC_OPERAND_TEMPORARY &&
                operands[j]->as.index + 1 > max_number)
                max_number = operands[j]->as.index + 1;
        }
    }
    return max_number;
}

static bool generate_reg(const TacProgram *tac, const SemanticInfo *semantic,
                         TargetProgram **out_target, DiagnosticList *diagnostics)
{
    TargetProgram *program;
    RegAllocator allocator;
    size_t i;
    uint32_t temp_count;
    TargetOperand ops[1];
    (void)semantic; /* 变量元数据由 TacProgram 携带，本后端不读取语义信息 */

    if (out_target == NULL || tac == NULL) {
        report_diag(diagnostics, DIAG_INTERNAL, NULL,
                    "code generation received invalid arguments");
        return false;
    }
    *out_target = NULL;

    program = (TargetProgram *)malloc(sizeof(TargetProgram));
    if (program == NULL) {
        report_diag(diagnostics, DIAG_INTERNAL, NULL,
                    "out of memory in code generation");
        return false;
    }
    target_program_init(program);

    /* 源文件：取第一条带文件名的源位置（span.file 由编译内存区拥有）。 */
    for (i = 0; i < tac->instruction_count; i++) {
        const SourceSpan *span = &tac->instructions[i].span;
        if (span->file != NULL && span->file[0] != '\0') {
            program->source_file = dup_string(span->file);
            if (program->source_file == NULL) {
                report_diag(diagnostics, DIAG_INTERNAL, NULL,
                            "out of memory in code generation");
                target_program_destroy(program);
                free(program);
                return false;
            }
            break;
        }
    }

    /* 变量映射表与 .int 声明（保持 TAC 变量表顺序，即声明顺序） */
    for (i = 0; i < tac->variable_count; i++) {
        const TacVariable *variable = &tac->variables[i];
        char ir_name[TARGET_TEXT_LEN];
        format_variable_name(ir_name, sizeof(ir_name), variable->symbol_id);
        if (!append_variable_info(program, ir_name, variable->source_name,
                                  variable->type, (int)variable->scope_id, false,
                                  variable->main_outer,
                                  &variable->declaration_span)) {
            report_diag(diagnostics, DIAG_INTERNAL, NULL,
                        "out of memory in code generation");
            target_program_destroy(program);
            free(program);
            return false;
        }
        if (!append_variable_decl(program, ir_name)) {
            report_diag(diagnostics, DIAG_INTERNAL, NULL,
                        "out of memory in code generation");
            target_program_destroy(program);
            free(program);
            return false;
        }
    }

    /* 临时变量映射 t1..tN → r1..rN */
    for (i = 0; i < tac->temporary_count; i++) {
        char temp_name[TARGET_TEXT_LEN];
        format_temp_name(temp_name, sizeof(temp_name), (uint32_t)i);
        if (!append_variable_info(program, temp_name, NULL,
                                  tac->temporary_types[i], 0, true, false,
                                  NULL)) {
            report_diag(diagnostics, DIAG_INTERNAL, NULL,
                        "out of memory in code generation");
            target_program_destroy(program);
            free(program);
            return false;
        }
        if (!append_temp_reg(program, temp_name, (uint32_t)i + 1)) {
            report_diag(diagnostics, DIAG_INTERNAL, NULL,
                        "out of memory in code generation");
            target_program_destroy(program);
            free(program);
            return false;
        }
    }

    temp_count = max_temp_number(tac);
    allocator.base = temp_count + 1;
    allocator.next = allocator.base;

    /* 入口标号 */
    ops[0] = make_label_operand("main");
    if (!emit(program, TARGET_OP_LABEL, ops, 1, -1, NULL)) {
        report_diag(diagnostics, DIAG_INTERNAL, NULL,
                    "out of memory in code generation");
        target_program_destroy(program);
        free(program);
        return false;
    }

    for (i = 0; i < tac->instruction_count; i++) {
        if (!translate_instruction(&allocator, program, &tac->instructions[i],
                                   diagnostics)) {
            target_program_destroy(program);
            free(program);
            return false;
        }
    }

    /* 程序结束 */
    if (!emit(program, TARGET_OP_HALT, NULL, 0, -1, NULL)) {
        report_diag(diagnostics, DIAG_INTERNAL, NULL,
                    "out of memory in code generation");
        target_program_destroy(program);
        free(program);
        return false;
    }

    *out_target = program;
    return true;
}

const CodegenBackend REG_BACKEND = {
    TARGET_NAME,
    generate_reg,
};

bool codegen_generate_reg(const TacProgram *tac, const SemanticInfo *semantic,
                          TargetProgram **out_target, DiagnosticList *diagnostics)
{
    return REG_BACKEND.generate(tac, semantic, out_target, diagnostics);
}

/* ------------------------------------------------------------------ */
/* 目标文件写出                                                         */
/* ------------------------------------------------------------------ */

static const char *opcode_name(TargetOpcode opcode)
{
    switch (opcode) {
    case TARGET_OP_MOVN:   return "movn";
    case TARGET_OP_MOV:    return "mov";
    case TARGET_OP_LOAD:   return "load";
    case TARGET_OP_STORE:  return "store";
    case TARGET_OP_ADD:    return "add";
    case TARGET_OP_SUB:    return "sub";
    case TARGET_OP_TIMES:  return "times";
    case TARGET_OP_DIV:    return "div";
    case TARGET_OP_NEG:    return "neg";
    case TARGET_OP_NOT:    return "not";
    case TARGET_OP_LT:     return "lt";
    case TARGET_OP_GT:     return "gt";
    case TARGET_OP_LE:     return "le";
    case TARGET_OP_GE:     return "ge";
    case TARGET_OP_EQ:     return "eq";
    case TARGET_OP_NE:     return "ne";
    case TARGET_OP_JMP:    return "jmp";
    case TARGET_OP_CJMP:   return "cjmp";
    case TARGET_OP_PRINTI: return "printi";
    case TARGET_OP_PRINTB: return "printb";
    case TARGET_OP_LABEL:  return "label";
    case TARGET_OP_HALT:   return "halt";
    case TARGET_OP_READB:  return "readb";
    case TARGET_OP_WRITEB: return "writeb";
    case TARGET_OP_MLOAD:  return "mload";
    case TARGET_OP_MSTORE: return "mstore";
    default:               return "?";
    }
}

/* 写出单个操作数到文本形式。 */
static void write_operand_text(FILE *out, const TargetOperand *operand)
{
    switch (operand->kind) {
    case TARGET_OPERAND_VAR:
        fprintf(out, "[%s]", operand->text);
        break;
    case TARGET_OPERAND_IMM:
        fprintf(out, "%d", operand->immediate);
        break;
    default:
        fprintf(out, "%s", operand->text);
        break;
    }
}

bool target_write_asm(const TargetProgram *program, const char *path)
{
    FILE *out;
    size_t i;
    int j;
    if (program == NULL || path == NULL)
        return false;
    out = fopen(path, "wb");
    if (out == NULL)
        return false;

    fprintf(out, ".target %s\n", program->target_name);
    fprintf(out, "\n");
    for (i = 0; i < program->variable_decl_count; i++)
        fprintf(out, ".int %s\n", program->variable_decls[i]);
    if (program->variable_decl_count > 0)
        fprintf(out, "\n");

    for (i = 0; i < program->instruction_count; i++) {
        const TargetInstruction *instruction = &program->instructions[i];
        if (instruction->opcode == TARGET_OP_LABEL) {
            fprintf(out, "%s:\n", instruction->operands[0].text);
            continue;
        }
        fprintf(out, "    %s", opcode_name(instruction->opcode));
        for (j = 0; j < instruction->operand_count; j++) {
            fprintf(out, j == 0 ? " " : ", ");
            write_operand_text(out, &instruction->operands[j]);
        }
        fprintf(out, "\n");
    }

    if (fclose(out) != 0)
        return false;
    return true;
}

/* ------------------------------------------------------------------ */
/* 映射文件写出（JSON）                                                  */
/* ------------------------------------------------------------------ */

static void write_json_string(FILE *out, const char *text)
{
    const unsigned char *cursor = (const unsigned char *)(text != NULL ? text : "");
    fputc('"', out);
    while (*cursor != '\0') {
        unsigned char ch = *cursor;
        switch (ch) {
        case '"':  fputs("\\\"", out); break;
        case '\\': fputs("\\\\", out); break;
        case '\b': fputs("\\b", out); break;
        case '\f': fputs("\\f", out); break;
        case '\n': fputs("\\n", out); break;
        case '\r': fputs("\\r", out); break;
        case '\t': fputs("\\t", out); break;
        default:
            if (ch < 0x20)
                fprintf(out, "\\u%04x", ch);
            else
                fputc(ch, out);
            break;
        }
        cursor++;
    }
    fputc('"', out);
}

bool target_write_map(const TargetProgram *program, const char *path)
{
    FILE *out;
    size_t i;
    bool first;
    if (program == NULL || path == NULL)
        return false;
    out = fopen(path, "wb");
    if (out == NULL)
        return false;

    fputs("{\n", out);
    fputs("  \"target\": ", out);
    write_json_string(out, program->target_name);
    fputs(",\n", out);
    fputs("  \"source\": ", out);
    write_json_string(out, program->source_file);
    fputs(",\n", out);

    /* 目标指令 → TAC 指令与源位置 */
    fputs("  \"instructions\": [\n", out);
    first = true;
    for (i = 0; i < program->instruction_count; i++) {
        const TargetInstruction *instruction = &program->instructions[i];
        if (!instruction->has_tac_id && !instruction->has_span)
            continue;
        fputs(first ? "    " : ",\n    ", out);
        first = false;
        fputs("{\"asm_index\": ", out);
        fprintf(out, "%zu", i);
        if (instruction->has_tac_id)
            fprintf(out, ", \"tac_id\": %u", instruction->tac_id);
        if (instruction->has_span) {
            fprintf(out, ", \"line\": %u, \"column\": %u",
                    instruction->span.line, instruction->span.column);
        }
        fputs("}", out);
    }
    fputs("\n  ],\n", out);

    /* 临时变量 → 虚拟寄存器 */
    fputs("  \"registers\": [\n", out);
    for (i = 0; i < program->temp_reg_count; i++) {
        const TargetTempReg *entry = &program->temp_regs[i];
        fputs(i == 0 ? "    " : ",\n    ", out);
        fputs("{\"temp\": ", out);
        write_json_string(out, entry->temp_name);
        fprintf(out, ", \"register\": \"r%u\"}", entry->register_number);
    }
    fputs("\n  ],\n", out);

    /* 变量映射（含 main 最外层标记，供虚拟机输出最终变量） */
    fputs("  \"variables\": [\n", out);
    for (i = 0; i < program->variable_count; i++) {
        const TargetVariableInfo *info = &program->variables[i];
        fputs(i == 0 ? "    " : ",\n    ", out);
        fputs("{\"ir_name\": ", out);
        write_json_string(out, info->ir_name);
        fputs(", \"name\": ", out);
        write_json_string(out, info->source_name);
        fputs(", \"type\": ", out);
        write_json_string(out, info->type_name);
        fprintf(out, ", \"scope_id\": %d, \"main_outer\": %s",
                info->scope_id, info->main_outer ? "true" : "false");
        if (info->has_declaration_span) {
            fprintf(out, ", \"line\": %u, \"column\": %u",
                    info->declaration_span.line, info->declaration_span.column);
        }
        fputs("}", out);
    }
    fputs("\n  ]\n", out);
    fputs("}\n", out);

    if (fclose(out) != 0)
        return false;
    return true;
}

bool target_write_files(const TargetProgram *program, const char *base_path)
{
    size_t base_len;
    char *asm_path;
    char *map_path;
    bool ok;
    if (program == NULL || base_path == NULL)
        return false;
    base_len = strlen(base_path);
    asm_path = (char *)malloc(base_len + 5);
    map_path = (char *)malloc(base_len + 10);
    if (asm_path == NULL || map_path == NULL) {
        free(asm_path);
        free(map_path);
        return false;
    }
    snprintf(asm_path, base_len + 5, "%s.asm", base_path);
    snprintf(map_path, base_len + 10, "%s.map.json", base_path);
    ok = target_write_asm(program, asm_path);
    if (ok && !target_write_map(program, map_path)) {
        remove(asm_path);
        ok = false;
    }
    free(asm_path);
    free(map_path);
    return ok;
}
