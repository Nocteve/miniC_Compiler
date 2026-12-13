#include "minic/tac.h"

#include <stdlib.h>
#include <string.h>

#include "minic/ast.h"
#include "minic/semantic.h"

const TacOperand TAC_NO_OPERAND = { TAC_OPERAND_LABEL, { .index = 0 } };

/* ---------------- 操作数 ---------------- */

TacOperand tac_const_int(int32_t value) {
    TacOperand op = { TAC_OPERAND_CONST_INT, { .int_value = value } };
    return op;
}

TacOperand tac_const_bool(bool value) {
    TacOperand op = { TAC_OPERAND_CONST_BOOL, { .bool_value = value } };
    return op;
}

TacOperand tac_variable(uint32_t symbol_id) {
    TacOperand op = { TAC_OPERAND_VARIABLE, { .index = symbol_id } };
    return op;
}

TacOperand tac_temporary(uint32_t index) {
    TacOperand op = { TAC_OPERAND_TEMPORARY, { .index = index } };
    return op;
}

TacOperand tac_label(uint32_t index) {
    TacOperand op = { TAC_OPERAND_LABEL, { .index = index } };
    return op;
}

bool tac_operand_is_value(const TacOperand *operand) {
    return operand->kind == TAC_OPERAND_CONST_INT ||
           operand->kind == TAC_OPERAND_CONST_BOOL ||
           operand->kind == TAC_OPERAND_VARIABLE ||
           operand->kind == TAC_OPERAND_TEMPORARY;
}

void tac_operand_to_string(const TacOperand *operand, char *buf, size_t buf_size) {
    switch (operand->kind) {
    case TAC_OPERAND_CONST_INT:
        snprintf(buf, buf_size, "%d", operand->as.int_value);
        break;
    case TAC_OPERAND_CONST_BOOL:
        snprintf(buf, buf_size, "%s", operand->as.bool_value ? "true" : "false");
        break;
    case TAC_OPERAND_VARIABLE:
        snprintf(buf, buf_size, "v%u", operand->as.index);
        break;
    case TAC_OPERAND_TEMPORARY:
        snprintf(buf, buf_size, "t%u", operand->as.index + 1);
        break;
    case TAC_OPERAND_LABEL:
        snprintf(buf, buf_size, "L%u", operand->as.index + 1);
        break;
    }
}

/* ---------------- 指令 ---------------- */

static const char *BINARY_OP_SYMBOLS[] = {
    "+", "-", "*", "/", "<", ">", "<=", ">=", "==", "!="
};

void tac_instruction_to_string(const TacInstruction *insn, char *buf, size_t buf_size) {
    char a[24], b[24], c[24];
    tac_operand_to_string(&insn->op1, a, sizeof(a));
    tac_operand_to_string(&insn->op2, b, sizeof(b));
    tac_operand_to_string(&insn->op3, c, sizeof(c));
    char r[24];
    tac_operand_to_string(&insn->result, r, sizeof(r));

    switch (insn->opcode) {
    case TAC_INSN_CONST:
        snprintf(buf, buf_size, "%s = %s", r, a);
        break;
    case TAC_INSN_BINARY:
        snprintf(buf, buf_size, "%s = %s %s %s", r, a,
                 BINARY_OP_SYMBOLS[insn->operator], b);
        break;
    case TAC_INSN_UNARY:
        snprintf(buf, buf_size, "%s = %s%s", r,
                 insn->operator == TAC_UNOP_NEG ? "-" : "!", a);
        break;
    case TAC_INSN_COPY:
        snprintf(buf, buf_size, "%s = %s", r, a);
        break;
    case TAC_INSN_CJMP:
        snprintf(buf, buf_size, "Cjmp(%s, %s, %s)", a, b, c);
        break;
    case TAC_INSN_JMP:
        snprintf(buf, buf_size, "Jmp %s", a);
        break;
    case TAC_INSN_LABEL:
        snprintf(buf, buf_size, "Label %s", a);
        break;
    case TAC_INSN_READ_BYTE:
        snprintf(buf, buf_size, "%s = ReadByte()", r);
        break;
    case TAC_INSN_WRITE_BYTE:
        snprintf(buf, buf_size, "WriteByte(%s)", a);
        break;
    case TAC_INSN_LOAD_MEM:
        snprintf(buf, buf_size, "%s = LoadMem(%s)", r, a);
        break;
    case TAC_INSN_STORE_MEM:
        snprintf(buf, buf_size, "StoreMem(%s, %s)", a, b);
        break;
    case TAC_INSN_PRINT_INT:
        snprintf(buf, buf_size, "PrintInt(%s)", a);
        break;
    case TAC_INSN_PRINT_BOOL:
        snprintf(buf, buf_size, "PrintBool(%s)", a);
        break;
    }
}

bool tac_instruction_may_trap(const TacInstruction *insn) {
    if (insn->opcode == TAC_INSN_UNARY)
        return insn->operator == TAC_UNOP_NEG;
    if (insn->opcode == TAC_INSN_WRITE_BYTE ||
        insn->opcode == TAC_INSN_LOAD_MEM ||
        insn->opcode == TAC_INSN_STORE_MEM)
        return true; /* write_byte 取值范围、load/store 地址由虚拟机检查 */
    if (insn->opcode != TAC_INSN_BINARY)
        return false;
    return insn->operator <= TAC_OP_DIV; /* 仅算术运算可能溢出或除零，比较运算不会陷阱 */
}

/* ---------------- 程序 ---------------- */

void tac_program_init(TacProgram *program) {
    memset(program, 0, sizeof(*program));
}

void tac_program_destroy(TacProgram *program) {
    if (!program)
        return;
    free(program->instructions);
    free(program->variables);
    free(program->temporary_types);
    free(program->labels);
    tac_program_init(program);
}

bool tac_program_clone(const TacProgram *src, TacProgram *out) {
    tac_program_init(out);
    out->instructions = malloc(sizeof(TacInstruction) *
                               (src->instruction_count ? src->instruction_count : 1));
    out->variables = malloc(sizeof(TacVariable) *
                            (src->variable_count ? src->variable_count : 1));
    out->temporary_types = malloc(sizeof(MinicType) *
                                  (src->temporary_count ? src->temporary_count : 1));
    out->labels = malloc(sizeof(TacLabel) * (src->label_count ? src->label_count : 1));
    if (!out->instructions || !out->variables || !out->temporary_types || !out->labels) {
        tac_program_destroy(out);
        return false;
    }
    if (src->instruction_count > 0)
        memcpy(out->instructions, src->instructions,
               sizeof(TacInstruction) * src->instruction_count);
    if (src->variable_count > 0)
        memcpy(out->variables, src->variables, sizeof(TacVariable) * src->variable_count);
    if (src->temporary_count > 0)
        memcpy(out->temporary_types, src->temporary_types,
               sizeof(MinicType) * src->temporary_count);
    if (src->label_count > 0)
        memcpy(out->labels, src->labels, sizeof(TacLabel) * src->label_count);
    out->instruction_count = src->instruction_count;
    out->instruction_capacity = src->instruction_count ? src->instruction_count : 1;
    out->variable_count = src->variable_count;
    out->temporary_count = src->temporary_count;
    out->label_count = src->label_count;
    return true;
}

void tac_print(const TacProgram *program, FILE *out) {
    for (size_t i = 0; i < program->instruction_count; i++) {
        char buf[96];
        tac_instruction_to_string(&program->instructions[i], buf, sizeof(buf));
        fprintf(out, "%s\n", buf);
    }
}


/* ---------------- AST -> TAC 翻译 ---------------- */

#include "minic/ast.h"
#include "minic/semantic.h"

typedef struct {
    TacProgram *tac;
    const SemanticInfo *semantic;
    DiagnosticList *diagnostics;
    bool failed;
} TacGenerator;

static SourceSpan tac_zero_span(void) {
    SourceSpan span = { NULL, 0, 0, 0, 0 };
    return span;
}

static void gen_fail(TacGenerator *gen, SourceSpan span, const char *message) {
    diag_report(gen->diagnostics, DIAG_IR, span, "%s", message);
    gen->failed = true;
}

static bool gen_reserve(TacProgram *tac, size_t additional) {
    if (tac->instruction_count + additional <= tac->instruction_capacity)
        return true;
    size_t capacity = tac->instruction_capacity ? tac->instruction_capacity * 2 : 16;
    while (capacity < tac->instruction_count + additional)
        capacity *= 2;
    TacInstruction *grown = realloc(tac->instructions, capacity * sizeof(TacInstruction));
    if (!grown)
        return false;
    tac->instructions = grown;
    tac->instruction_capacity = capacity;
    return true;
}

static TacInstruction *gen_emit(TacGenerator *gen,
                                TacOpcode opcode,
                                uint8_t operator,
                                TacOperand op1,
                                TacOperand op2,
                                TacOperand op3,
                                TacOperand result,
                                SourceSpan span) {
    if (!gen_reserve(gen->tac, 1)) {
        gen_fail(gen, span, "内部错误：TAC 指令数组内存分配失败");
        return NULL;
    }
    TacInstruction *insn = &gen->tac->instructions[gen->tac->instruction_count++];
    insn->instruction_id = (uint32_t)gen->tac->instruction_count;
    insn->opcode = opcode;
    insn->operator = operator;
    insn->op1 = op1;
    insn->op2 = op2;
    insn->op3 = op3;
    insn->result = result;
    insn->span = span;
    return insn;
}

/* 申请一个新临时变量并登记其类型（来自语义标注的表达式类型）。 */
static TacOperand gen_new_temp(TacGenerator *gen, MinicType type, SourceSpan span) {
    (void)span;
    TacProgram *tac = gen->tac;
    MinicType *grown = realloc(tac->temporary_types,
                               (tac->temporary_count + 1) * sizeof(MinicType));
    if (!grown) {
        gen_fail(gen, span, "内部错误：临时变量表内存分配失败");
        return TAC_NO_OPERAND;
    }
    tac->temporary_types = grown;
    tac->temporary_types[tac->temporary_count] = type;
    TacOperand temp = tac_temporary((uint32_t)tac->temporary_count);
    tac->temporary_count++;
    return temp;
}

/* 申请一个新标号，返回操作数（L<number>）。 */
static TacOperand gen_new_label(TacGenerator *gen, SourceSpan span) {
    (void)span;
    TacProgram *tac = gen->tac;
    TacLabel *grown = realloc(tac->labels, (tac->label_count + 1) * sizeof(TacLabel));
    if (!grown) {
        gen_fail(gen, span, "内部错误：标号表内存分配失败");
        return TAC_NO_OPERAND;
    }
    tac->labels = grown;
    tac->labels[tac->label_count].index = (uint32_t)tac->label_count;
    tac->labels[tac->label_count].span = span;
    TacOperand label = tac_label((uint32_t)tac->label_count);
    tac->label_count++;
    return label;
}

/* 节点绑定的符号（语义阶段标注 node_symbols）。 */
static SymbolId gen_node_symbol(const TacGenerator *gen, const AstNode *node) {
    if (!gen->semantic || node->id == 0 || node->id >= gen->semantic->node_count)
        return 0;
    return gen->semantic->node_symbols[node->id];
}

/* 表达式的推导类型（语义阶段标注 node_types）。 */
static MinicType gen_node_type(const TacGenerator *gen, const AstNode *node) {
    if (!gen->semantic || node->id == 0 || node->id >= gen->semantic->node_count)
        return MINIC_TYPE_INVALID;
    return gen->semantic->node_types[node->id];
}

static const Symbol *gen_symbol(const TacGenerator *gen, SymbolId symbol_id) {
    if (!gen->semantic || symbol_id == 0)
        return NULL;
    return symbol_get(gen->semantic->symbols, symbol_id);
}

static TacOperand gen_translate_expr(TacGenerator *gen, const AstNode *node);

/* 把值操作数写入目标（源变量或已申请的临时变量）。 */
static void gen_store_operand(TacGenerator *gen,
                              TacOperand target,
                              TacOperand value,
                              SourceSpan span) {
    if (value.kind == TAC_OPERAND_CONST_INT || value.kind == TAC_OPERAND_CONST_BOOL)
        gen_emit(gen, TAC_INSN_CONST, 0, value, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 target, span);
    else
        gen_emit(gen, TAC_INSN_COPY, 0, value, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 target, span);
}

/* 短路逻辑与/或，严格按规格 5.1 / 5.2 的控制流形状生成。 */
static TacOperand gen_translate_short_circuit(TacGenerator *gen, const AstBinary *node) {
    bool is_and = node->op == AST_BIN_AND;
    TacOperand result = gen_new_temp(gen, gen_node_type(gen, &node->base), node->base.span);

    /* t = false（&&）或 t = true（||） */
    gen_emit(gen, TAC_INSN_CONST, 0,
             tac_const_bool(!is_and), TAC_NO_OPERAND, TAC_NO_OPERAND,
             result, node->base.span);

    TacOperand l_right = gen_new_label(gen, node->base.span);
    TacOperand l_end = gen_new_label(gen, node->base.span);

    TacOperand a = gen_translate_expr(gen, node->lhs);
    if (gen->failed)
        return TAC_NO_OPERAND;
    /* &&: 真则求右侧；||: 假则求右侧 */
    gen_emit(gen, TAC_INSN_CJMP, 0, a,
             is_and ? l_right : l_end, is_and ? l_end : l_right,
             TAC_NO_OPERAND, node->base.span);
    gen_emit(gen, TAC_INSN_LABEL, 0, l_right, TAC_NO_OPERAND, TAC_NO_OPERAND,
             TAC_NO_OPERAND, node->base.span);

    TacOperand b = gen_translate_expr(gen, node->rhs);
    if (gen->failed)
        return TAC_NO_OPERAND;
    gen_store_operand(gen, result, b, node->rhs->span);
    gen_emit(gen, TAC_INSN_LABEL, 0, l_end, TAC_NO_OPERAND, TAC_NO_OPERAND,
             TAC_NO_OPERAND, node->base.span);
    return result;
}

static TacOperand gen_translate_expr(TacGenerator *gen, const AstNode *node) {
    switch (node->kind) {
    case AST_INT_LITERAL:
        return tac_const_int(((const AstIntLiteral *)node)->value);
    case AST_BOOL_LITERAL:
        return tac_const_bool(((const AstBoolLiteral *)node)->value);
    case AST_IDENTIFIER: {
        SymbolId symbol_id = gen_node_symbol(gen, node);
        const Symbol *symbol = gen_symbol(gen, symbol_id);
        if (!symbol) {
            gen_fail(gen, node->span, "内部错误：变量引用未绑定符号");
            return TAC_NO_OPERAND;
        }
        return tac_variable(symbol->id);
    }
    case AST_UNARY: {
        const AstUnary *unary = (const AstUnary *)node;
        if (unary->op == AST_UNARY_POS) {
            /* 一元 + 不改变值，按复制/透传处理，不生成指令（规格 4.3） */
            return gen_translate_expr(gen, unary->operand);
        }
        TacOperand operand = gen_translate_expr(gen, unary->operand);
        if (gen->failed)
            return TAC_NO_OPERAND;
        TacOperand result = gen_new_temp(gen, gen_node_type(gen, node), node->span);
        gen_emit(gen, TAC_INSN_UNARY,
                 unary->op == AST_UNARY_NEG ? TAC_UNOP_NEG : TAC_UNOP_NOT,
                 operand, TAC_NO_OPERAND, TAC_NO_OPERAND, result, node->span);
        return result;
    }
    case AST_BINARY: {
        const AstBinary *binary = (const AstBinary *)node;
        if (binary->op == AST_BIN_AND || binary->op == AST_BIN_OR)
            return gen_translate_short_circuit(gen, binary);
        /* 先左后右，申请临时变量保存结果（规格 4.2） */
        TacOperand lhs = gen_translate_expr(gen, binary->lhs);
        TacOperand rhs = gen_translate_expr(gen, binary->rhs);
        if (gen->failed)
            return TAC_NO_OPERAND;
        TacOperand result = gen_new_temp(gen, gen_node_type(gen, node), node->span);
        gen_emit(gen, TAC_INSN_BINARY, (uint8_t)binary->op,
                 lhs, rhs, TAC_NO_OPERAND, result, node->span);
        return result;
    }
    case AST_READ_BYTE: {
        /* 结果类型由语义标注（int），读入的取值范围由虚拟机检查 */
        TacOperand result = gen_new_temp(gen, gen_node_type(gen, node), node->span);
        gen_emit(gen, TAC_INSN_READ_BYTE, 0,
                 TAC_NO_OPERAND, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 result, node->span);
        return result;
    }
    case AST_LOAD: {
        const AstLoad *load = (const AstLoad *)node;
        TacOperand address = gen_translate_expr(gen, load->address);
        TacOperand result;
        if (gen->failed)
            return TAC_NO_OPERAND;
        result = gen_new_temp(gen, gen_node_type(gen, node), node->span);
        gen_emit(gen, TAC_INSN_LOAD_MEM, 0,
                 address, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 result, node->span);
        return result;
    }
    default:
        gen_fail(gen, node->span, "内部错误：表达式节点类型非法");
        return TAC_NO_OPERAND;
    }
}

static void gen_translate_stmt(TacGenerator *gen, const AstNode *node);

/* 语句块按源代码顺序展开。 */
static void gen_translate_block(TacGenerator *gen, const AstBlock *block) {
    for (size_t i = 0; i < block->count; i++)
        gen_translate_stmt(gen, block->items[i]);
}

static void gen_translate_stmt(TacGenerator *gen, const AstNode *node) {
    switch (node->kind) {
    case AST_BLOCK:
        gen_translate_block(gen, (const AstBlock *)node);
        break;
    case AST_EMPTY:
        break;
    case AST_WRITE_BYTE: {
        const AstWriteByte *write_byte = (const AstWriteByte *)node;
        TacOperand value = gen_translate_expr(gen, write_byte->value);
        if (gen->failed)
            return;
        gen_emit(gen, TAC_INSN_WRITE_BYTE, 0,
                 value, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        break;
    }
    case AST_STORE: {
        const AstStore *store = (const AstStore *)node;
        TacOperand address = gen_translate_expr(gen, store->address);
        TacOperand value;
        if (gen->failed)
            return;
        value = gen_translate_expr(gen, store->value);
        if (gen->failed)
            return;
        gen_emit(gen, TAC_INSN_STORE_MEM, 0,
                 address, value, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        break;
    }
    case AST_PRINT_INT: {
        const AstPrintInt *print_int = (const AstPrintInt *)node;
        TacOperand value = gen_translate_expr(gen, print_int->value);
        if (gen->failed)
            return;
        gen_emit(gen, TAC_INSN_PRINT_INT, 0,
                 value, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        break;
    }
    case AST_PRINT_BOOL: {
        const AstPrintBool *print_bool = (const AstPrintBool *)node;
        TacOperand value = gen_translate_expr(gen, print_bool->value);
        if (gen->failed)
            return;
        gen_emit(gen, TAC_INSN_PRINT_BOOL, 0,
                 value, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        break;
    }
    case AST_DECLARATION: {
        const AstDeclaration *decl = (const AstDeclaration *)node;
        const Symbol *symbol = gen_symbol(gen, gen_node_symbol(gen, node));
        if (!symbol) {
            gen_fail(gen, node->span, "内部错误：声明未绑定符号");
            return;
        }
        TacOperand target = tac_variable(symbol->id);
        if (decl->init) {
            TacOperand value = gen_translate_expr(gen, decl->init);
            if (gen->failed)
                return;
            gen_store_operand(gen, target, value, node->span);
        } else {
            /* 未显式初始化的声明生成默认值赋值（规格 4.4） */
            TacOperand value = symbol->type == MINIC_TYPE_BOOL
                                   ? tac_const_bool(false)
                                   : tac_const_int(0);
            gen_emit(gen, TAC_INSN_CONST, 0, value, TAC_NO_OPERAND, TAC_NO_OPERAND,
                     target, node->span);
        }
        break;
    }
    case AST_ASSIGN: {
        const AstAssign *assign = (const AstAssign *)node;
        const Symbol *symbol = gen_symbol(gen, gen_node_symbol(gen, node));
        if (!symbol) {
            gen_fail(gen, node->span, "内部错误：赋值目标未绑定符号");
            return;
        }
        TacOperand value = gen_translate_expr(gen, assign->value);
        if (gen->failed)
            return;
        gen_store_operand(gen, tac_variable(symbol->id), value, node->span);
        break;
    }
    case AST_IF: {
        /* 规格 4.6 的控制流形状 */
        const AstIf *if_stmt = (const AstIf *)node;
        TacOperand cond = gen_translate_expr(gen, if_stmt->cond);
        if (gen->failed)
            return;
        TacOperand l_then = gen_new_label(gen, node->span);
        TacOperand l_else = gen_new_label(gen, node->span);
        TacOperand l_end = TAC_NO_OPERAND;
        if (if_stmt->else_branch)
            l_end = gen_new_label(gen, node->span);
        gen_emit(gen, TAC_INSN_CJMP, 0, cond, l_then, l_else,
                 TAC_NO_OPERAND, node->span);
        gen_emit(gen, TAC_INSN_LABEL, 0, l_then, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        gen_translate_stmt(gen, if_stmt->then_branch);
        if (if_stmt->else_branch) {
            gen_emit(gen, TAC_INSN_JMP, 0, l_end, TAC_NO_OPERAND, TAC_NO_OPERAND,
                     TAC_NO_OPERAND, node->span);
            gen_emit(gen, TAC_INSN_LABEL, 0, l_else, TAC_NO_OPERAND, TAC_NO_OPERAND,
                     TAC_NO_OPERAND, node->span);
            gen_translate_stmt(gen, if_stmt->else_branch);
            gen_emit(gen, TAC_INSN_LABEL, 0, l_end, TAC_NO_OPERAND, TAC_NO_OPERAND,
                     TAC_NO_OPERAND, node->span);
        } else {
            gen_emit(gen, TAC_INSN_LABEL, 0, l_else, TAC_NO_OPERAND, TAC_NO_OPERAND,
                     TAC_NO_OPERAND, node->span);
        }
        break;
    }
    case AST_WHILE: {
        /* 规格 4.7 的控制流形状 */
        const AstWhile *while_stmt = (const AstWhile *)node;
        TacOperand l_cond = gen_new_label(gen, node->span);
        TacOperand l_body = gen_new_label(gen, node->span);
        TacOperand l_end = gen_new_label(gen, node->span);
        gen_emit(gen, TAC_INSN_LABEL, 0, l_cond, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        TacOperand cond = gen_translate_expr(gen, while_stmt->cond);
        if (gen->failed)
            return;
        gen_emit(gen, TAC_INSN_CJMP, 0, cond, l_body, l_end,
                 TAC_NO_OPERAND, node->span);
        gen_emit(gen, TAC_INSN_LABEL, 0, l_body, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        gen_translate_stmt(gen, while_stmt->body);
        gen_emit(gen, TAC_INSN_JMP, 0, l_cond, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        gen_emit(gen, TAC_INSN_LABEL, 0, l_end, TAC_NO_OPERAND, TAC_NO_OPERAND,
                 TAC_NO_OPERAND, node->span);
        break;
    }
    default:
        gen_fail(gen, node->span, "内部错误：语句节点类型非法");
        break;
    }
}

bool tac_generate(const AstProgram *program,
                  const SemanticInfo *semantic,
                  TacProgram **out_tac,
                  DiagnosticList *diagnostics) {
    if (!program || !program->body || !semantic || !out_tac) {
        if (diagnostics)
            diag_report(diagnostics, DIAG_IR, tac_zero_span(),
                        "内部错误：tac_generate 输入不完整");
        return false;
    }
    TacProgram *tac = malloc(sizeof(TacProgram));
    if (!tac)
        return false;
    tac_program_init(tac);

    /* 变量元数据从符号表复制；symbol_id 即 v 编号（规格 2.2） */
    size_t count = symbol_count(semantic->symbols);
    tac->variables = malloc(sizeof(TacVariable) * (count ? count : 1));
    if (!tac->variables) {
        free(tac);
        return false;
    }
    for (size_t i = 0; i < count; i++) {
        const Symbol *symbol = symbol_get(semantic->symbols, (SymbolId)(i + 1));
        tac->variables[i].symbol_id = symbol->id;
        tac->variables[i].source_name = symbol->name;
        tac->variables[i].type = symbol->type;
        tac->variables[i].scope_id = symbol->scope_id;
        tac->variables[i].main_outer = symbol->main_outer;
        tac->variables[i].declaration_span = symbol->declaration_span;
        tac->variable_count++;
    }

    TacGenerator gen = { tac, semantic, diagnostics, false };
    gen_translate_block(&gen, program->body);
    if (gen.failed || !tac_validate(tac, diagnostics)) {
        tac_program_destroy(tac);
        free(tac);
        return false;
    }
    *out_tac = tac;
    return true;
}

/* ---------------- 合法性检查（规格 3.4） ---------------- */

static bool var_type_of(const TacProgram *program, uint32_t symbol_id, MinicType *out) {
    for (size_t i = 0; i < program->variable_count; i++) {
        if (program->variables[i].symbol_id == symbol_id) {
            *out = program->variables[i].type;
            return true;
        }
    }
    return false;
}

static bool operand_type_of(const TacProgram *program,
                            const TacOperand *operand,
                            MinicType *out) {
    switch (operand->kind) {
    case TAC_OPERAND_CONST_INT:
        *out = MINIC_TYPE_INT;
        return true;
    case TAC_OPERAND_CONST_BOOL:
        *out = MINIC_TYPE_BOOL;
        return true;
    case TAC_OPERAND_VARIABLE:
        return var_type_of(program, operand->as.index, out);
    case TAC_OPERAND_TEMPORARY:
        if (operand->as.index >= program->temporary_count)
            return false;
        *out = program->temporary_types[operand->as.index];
        return true;
    default:
        return false;
    }
}

static bool validate_fail(DiagnosticList *diagnostics,
                          const TacInstruction *insn,
                          const char *message) {
    diag_report(diagnostics, DIAG_IR, insn->span, "%s", message);
    return false;
}

bool tac_validate(const TacProgram *program, DiagnosticList *diagnostics) {
    bool ok = true;
    bool *label_defined = calloc(program->label_count ? program->label_count : 1,
                                 sizeof(bool));
    if (!label_defined) {
        if (diagnostics)
            diag_report(diagnostics, DIAG_IR, tac_zero_span(),
                        "内部错误：TAC 合法性检查内存分配失败");
        return false;
    }

    for (size_t i = 0; i < program->instruction_count; i++) {
        const TacInstruction *insn = &program->instructions[i];
        MinicType t1 = MINIC_TYPE_INT, t2 = MINIC_TYPE_INT, t3 = MINIC_TYPE_INT;

        if (insn->opcode <= TAC_INSN_COPY) {
            /* 赋值目标不是常量或标号 */
            if (insn->result.kind != TAC_OPERAND_VARIABLE &&
                insn->result.kind != TAC_OPERAND_TEMPORARY) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：赋值目标必须是变量或临时变量");
                continue;
            }
            if (!operand_type_of(program, &insn->result, &t1)) {
                ok = validate_fail(diagnostics, insn, "IR 错误：赋值目标未声明");
                continue;
            }
        }

        switch (insn->opcode) {
        case TAC_INSN_CONST:
            if (insn->op1.kind != TAC_OPERAND_CONST_INT &&
                insn->op1.kind != TAC_OPERAND_CONST_BOOL) {
                ok = validate_fail(diagnostics, insn, "IR 错误：常量赋值右侧必须是常量");
                continue;
            }
            if ((insn->op1.kind == TAC_OPERAND_CONST_BOOL) != (t1 == MINIC_TYPE_BOOL)) {
                ok = validate_fail(diagnostics, insn, "IR 错误：常量赋值类型不匹配");
                continue;
            }
            break;
        case TAC_INSN_BINARY:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                !operand_type_of(program, &insn->op2, &t2) ||
                !operand_type_of(program, &insn->result, &t3)) {
                ok = validate_fail(diagnostics, insn, "IR 错误：二元运算操作数未声明");
                continue;
            }
            if (insn->operator <= TAC_OP_DIV) {
                if (t1 != MINIC_TYPE_INT || t2 != MINIC_TYPE_INT ||
                    t3 != MINIC_TYPE_INT) {
                    ok = validate_fail(diagnostics, insn, "IR 错误：算术运算必须是 int");
                    continue;
                }
            } else if (insn->operator <= TAC_OP_GE) {
                if (t1 != MINIC_TYPE_INT || t2 != MINIC_TYPE_INT ||
                    t3 != MINIC_TYPE_BOOL) {
                    ok = validate_fail(diagnostics, insn,
                                       "IR 错误：关系运算必须是 int 且结果为 bool");
                    continue;
                }
            } else {
                if (t1 != t2 || t3 != MINIC_TYPE_BOOL) {
                    ok = validate_fail(diagnostics, insn,
                                       "IR 错误：相等运算操作数类型必须相同且结果为 bool");
                    continue;
                }
            }
            break;
        case TAC_INSN_UNARY:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                !operand_type_of(program, &insn->result, &t2)) {
                ok = validate_fail(diagnostics, insn, "IR 错误：一元运算操作数未声明");
                continue;
            }
            if (insn->operator == TAC_UNOP_NEG) {
                if (t1 != MINIC_TYPE_INT || t2 != MINIC_TYPE_INT)
                    ok = validate_fail(diagnostics, insn,
                                       "IR 错误：一元负号必须是 int");
            } else if (t1 != MINIC_TYPE_BOOL || t2 != MINIC_TYPE_BOOL) {
                ok = validate_fail(diagnostics, insn, "IR 错误：逻辑非必须是 bool");
            }
            break;
        case TAC_INSN_COPY:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                !operand_type_of(program, &insn->result, &t2) || t1 != t2) {
                ok = validate_fail(diagnostics, insn, "IR 错误：复制操作数类型不匹配");
                continue;
            }
            break;
        case TAC_INSN_CJMP:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                t1 != MINIC_TYPE_BOOL || insn->op2.kind != TAC_OPERAND_LABEL ||
                insn->op3.kind != TAC_OPERAND_LABEL) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：Cjmp 条件必须是 bool 且目标必须是标号");
                continue;
            }
            break;
        case TAC_INSN_JMP:
            if (insn->op1.kind != TAC_OPERAND_LABEL) {
                ok = validate_fail(diagnostics, insn, "IR 错误：Jmp 目标必须是标号");
                continue;
            }
            break;
        case TAC_INSN_LABEL:
            if (insn->op1.kind != TAC_OPERAND_LABEL) {
                ok = validate_fail(diagnostics, insn, "IR 错误：Label 操作数必须是标号");
                continue;
            }
            if (insn->op1.as.index >= program->label_count) {
                ok = validate_fail(diagnostics, insn, "IR 错误：标号越界");
                continue;
            }
            /* 每个标号最多定义一次 */
            if (label_defined[insn->op1.as.index]) {
                ok = validate_fail(diagnostics, insn, "IR 错误：标号重复定义");
                continue;
            }
            label_defined[insn->op1.as.index] = true;
            break;
        case TAC_INSN_READ_BYTE:
            if (insn->result.kind != TAC_OPERAND_VARIABLE &&
                insn->result.kind != TAC_OPERAND_TEMPORARY) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：ReadByte 结果必须是变量或临时变量");
                continue;
            }
            if (!operand_type_of(program, &insn->result, &t1) ||
                t1 != MINIC_TYPE_INT) {
                ok = validate_fail(diagnostics, insn, "IR 错误：ReadByte 结果必须是 int");
                continue;
            }
            break;
        case TAC_INSN_WRITE_BYTE:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                t1 != MINIC_TYPE_INT) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：WriteByte 参数必须是 int");
                continue;
            }
            break;
        case TAC_INSN_LOAD_MEM:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                t1 != MINIC_TYPE_INT) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：LoadMem 地址必须是 int");
                continue;
            }
            if (insn->result.kind != TAC_OPERAND_VARIABLE &&
                insn->result.kind != TAC_OPERAND_TEMPORARY) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：LoadMem 结果必须是变量或临时变量");
                continue;
            }
            if (!operand_type_of(program, &insn->result, &t2) ||
                t2 != MINIC_TYPE_INT) {
                ok = validate_fail(diagnostics, insn, "IR 错误：LoadMem 结果必须是 int");
                continue;
            }
            break;
        case TAC_INSN_STORE_MEM:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                !operand_type_of(program, &insn->op2, &t2) ||
                t1 != MINIC_TYPE_INT || t2 != MINIC_TYPE_INT) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：StoreMem 地址与值必须是 int");
                continue;
            }
            break;
        case TAC_INSN_PRINT_INT:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                t1 != MINIC_TYPE_INT) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：PrintInt 参数必须是 int");
                continue;
            }
            break;
        case TAC_INSN_PRINT_BOOL:
            if (!operand_type_of(program, &insn->op1, &t1) ||
                t1 != MINIC_TYPE_BOOL) {
                ok = validate_fail(diagnostics, insn,
                                   "IR 错误：PrintBool 参数必须是 bool");
                continue;
            }
            break;
        default:
            break;
        }
    }

    /* 所有跳转目标均已定义 */
    if (ok) {
        for (size_t i = 0; i < program->instruction_count; i++) {
            const TacInstruction *insn = &program->instructions[i];
            const TacOperand *targets[2];
            size_t target_count = 0;
            if (insn->opcode == TAC_INSN_JMP)
                targets[target_count++] = &insn->op1;
            else if (insn->opcode == TAC_INSN_CJMP) {
                targets[target_count++] = &insn->op2;
                targets[target_count++] = &insn->op3;
            }
            for (size_t k = 0; k < target_count; k++) {
                if (targets[k]->as.index >= program->label_count ||
                    !label_defined[targets[k]->as.index]) {
                    ok = validate_fail(diagnostics, insn, "IR 错误：跳转目标未定义");
                }
            }
        }
    }

    free(label_defined);
    return ok;
}
