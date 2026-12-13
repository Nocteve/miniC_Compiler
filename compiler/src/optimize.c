#include "minic/optimize.h"

#include <stdlib.h>
#include <string.h>

#include "minic/cfg.h"

/* 常量传播格（规格 9）：TOP 尚无信息 / CONST(c) 确定为常量 / NAC 不是可传播常量 */
typedef enum { CP_TOP = 0, CP_CONST, CP_NAC } CpState;

typedef struct {
    uint8_t state;
    MinicType type;
    int32_t value;
} CpCell;

typedef struct {
    CpCell value;
    bool is_const;
} ConstValue;

/* ---------------- 常量求值（含溢出与除零安全性检查，规格 8） ---------------- */

static bool fits_int32(int64_t value) {
    return value >= INT32_MIN && value <= INT32_MAX;
}

static bool eval_binary(uint8_t op, ConstValue l, ConstValue r, ConstValue *out) {
    int64_t wide;
    switch (op) {
    case TAC_OP_ADD:
        wide = (int64_t)l.value.value + r.value.value;
        if (!fits_int32(wide))
            return false;
        out->value.type = MINIC_TYPE_INT;
        out->value.value = (int32_t)wide;
        break;
    case TAC_OP_SUB:
        wide = (int64_t)l.value.value - r.value.value;
        if (!fits_int32(wide))
            return false;
        out->value.type = MINIC_TYPE_INT;
        out->value.value = (int32_t)wide;
        break;
    case TAC_OP_MUL:
        wide = (int64_t)l.value.value * r.value.value;
        if (!fits_int32(wide))
            return false;
        out->value.type = MINIC_TYPE_INT;
        out->value.value = (int32_t)wide;
        break;
    case TAC_OP_DIV:
        if (r.value.value == 0)
            return false; /* 除零不得折叠，保留原运算以报告相同运行时错误 */
        if (l.value.value == INT32_MIN && r.value.value == -1)
            return false;
        out->value.type = MINIC_TYPE_INT;
        out->value.value = l.value.value / r.value.value; /* C 除法向零截断 */
        break;
    case TAC_OP_LT: case TAC_OP_GT: case TAC_OP_LE: case TAC_OP_GE:
    case TAC_OP_EQ: case TAC_OP_NE: {
        int32_t a = l.value.value, b = r.value.value;
        bool result;
        switch (op) {
        case TAC_OP_LT: result = a < b; break;
        case TAC_OP_GT: result = a > b; break;
        case TAC_OP_LE: result = a <= b; break;
        case TAC_OP_GE: result = a >= b; break;
        case TAC_OP_EQ: result = a == b; break;
        default:        result = a != b; break;
        }
        out->value.type = MINIC_TYPE_BOOL;
        out->value.value = result;
        break;
    }
    default:
        return false;
    }
    out->is_const = true;
    return true;
}

static bool eval_unary(uint8_t op, ConstValue v, ConstValue *out) {
    if (op == TAC_UNOP_NEG) {
        if (v.value.value == INT32_MIN)
            return false; /* 溢出不得折叠 */
        out->value.type = MINIC_TYPE_INT;
        out->value.value = -v.value.value;
    } else {
        out->value.type = MINIC_TYPE_BOOL;
        out->value.value = !v.value.value;
    }
    out->is_const = true;
    return true;
}

/* ---------------- 变量编号映射 ---------------- */

/* 槽位：临时变量 t1.. 占 0..temp_count-1，源变量 v1.. 占 temp_count..n-1 */
static bool operand_slot(const TacProgram *tac,
                         const TacOperand *operand,
                         size_t temp_count,
                         size_t *out_slot) {
    if (operand->kind == TAC_OPERAND_TEMPORARY) {
        if (operand->as.index >= tac->temporary_count)
            return false;
        *out_slot = operand->as.index;
        return true;
    }
    if (operand->kind == TAC_OPERAND_VARIABLE) {
        if (operand->as.index == 0 || operand->as.index > tac->variable_count)
            return false;
        *out_slot = temp_count + operand->as.index - 1;
        return true;
    }
    return false;
}

static TacOperand const_operand_from(MinicType type, int32_t value) {
    return type == MINIC_TYPE_BOOL ? tac_const_bool(value != 0)
                                   : tac_const_int(value);
}

/* ---------------- 常量传播：CFG 上前向数据流分析 ---------------- */

typedef struct {
    TacProgram *tac;
    size_t temp_count;
    size_t var_count;
    size_t n;               /* 变量槽位总数 */
    CpCell *in_state;       /* block_count 行，每行 n 个 */
    CpCell *out_state;
    size_t constant_propagations;
} CpContext;

static CpCell cp_join(CpCell a, CpCell b) {
    if (a.state == CP_TOP)
        return b;
    if (b.state == CP_TOP)
        return a;
    if (a.state == CP_CONST && b.state == CP_CONST &&
        a.type == b.type && a.value == b.value)
        return a;
    CpCell nac = { CP_NAC, MINIC_TYPE_INT, 0 };
    return nac;
}

static bool cp_cell_equal(CpCell a, CpCell b) {
    if (a.state != b.state)
        return false;
    return a.state != CP_CONST ||
           (a.type == b.type && a.value == b.value);
}

/* 读取操作数在状态 st 下的常量值；不是常量返回 is_const=false。 */
static ConstValue cp_operand_value(CpContext *ctx,
                                   const TacOperand *operand,
                                   const CpCell *st) {
    ConstValue result = { { CP_TOP, MINIC_TYPE_INT, 0 }, false };
    if (operand->kind == TAC_OPERAND_CONST_INT) {
        result.value.type = MINIC_TYPE_INT;
        result.value.value = operand->as.int_value;
        result.is_const = true;
        return result;
    }
    if (operand->kind == TAC_OPERAND_CONST_BOOL) {
        result.value.type = MINIC_TYPE_BOOL;
        result.value.value = operand->as.bool_value;
        result.is_const = true;
        return result;
    }
    size_t slot;
    if (!operand_slot(ctx->tac, operand, ctx->temp_count, &slot))
        return result;
    if (st[slot].state == CP_CONST) {
        result.value.type = st[slot].type;
        result.value.value = st[slot].value;
        result.is_const = true;
    }
    return result;
}

/* 若操作数确定为常量，用常量替换之（只替换读取操作数）。 */
static void cp_replace_operand(CpContext *ctx,
                               TacOperand *operand,
                               CpCell *st) {
    if (operand->kind != TAC_OPERAND_VARIABLE &&
        operand->kind != TAC_OPERAND_TEMPORARY)
        return;
    size_t slot;
    if (!operand_slot(ctx->tac, operand, ctx->temp_count, &slot))
        return;
    if (st[slot].state == CP_CONST) {
        *operand = const_operand_from(st[slot].type, st[slot].value);
        ctx->constant_propagations++;
    }
}

/* 单条指令的抽象状态转移（只更新状态，不改写指令）。 */
static void cp_update_state(CpContext *ctx,
                            const TacInstruction *insn,
                            CpCell *st) {
    size_t result_slot;
    bool has_result = operand_slot(ctx->tac, &insn->result,
                                   ctx->temp_count, &result_slot);

    switch (insn->opcode) {
    case TAC_INSN_CONST:
        if (has_result) {
            st[result_slot].state = CP_CONST;
            if (insn->op1.kind == TAC_OPERAND_CONST_BOOL) {
                st[result_slot].type = MINIC_TYPE_BOOL;
                st[result_slot].value = insn->op1.as.bool_value;
            } else {
                st[result_slot].type = MINIC_TYPE_INT;
                st[result_slot].value = insn->op1.as.int_value;
            }
        }
        break;
    case TAC_INSN_COPY: {
        if (!has_result)
            break;
        CpCell next = { CP_TOP, MINIC_TYPE_INT, 0 };
        if (insn->op1.kind == TAC_OPERAND_CONST_INT ||
            insn->op1.kind == TAC_OPERAND_CONST_BOOL) {
            next.state = CP_CONST;
            next.type = insn->op1.kind == TAC_OPERAND_CONST_BOOL
                            ? MINIC_TYPE_BOOL : MINIC_TYPE_INT;
            next.value = insn->op1.kind == TAC_OPERAND_CONST_BOOL
                             ? insn->op1.as.bool_value : insn->op1.as.int_value;
        } else {
            size_t slot;
            if (operand_slot(ctx->tac, &insn->op1, ctx->temp_count, &slot))
                next = st[slot];
        }
        st[result_slot] = next;
        break;
    }
    case TAC_INSN_BINARY: {
        if (!has_result)
            break;
        ConstValue l = cp_operand_value(ctx, &insn->op1, st);
        ConstValue r = cp_operand_value(ctx, &insn->op2, st);
        ConstValue folded;
        if (l.is_const && r.is_const && eval_binary(insn->operator, l, r, &folded))
            st[result_slot] = (CpCell){ CP_CONST, folded.value.type,
                                        folded.value.value };
        else
            st[result_slot] = (CpCell){ CP_NAC, MINIC_TYPE_INT, 0 };
        break;
    }
    case TAC_INSN_UNARY: {
        if (!has_result)
            break;
        ConstValue v = cp_operand_value(ctx, &insn->op1, st);
        ConstValue folded;
        if (v.is_const && eval_unary(insn->operator, v, &folded))
            st[result_slot] = (CpCell){ CP_CONST, folded.value.type,
                                        folded.value.value };
        else
            st[result_slot] = (CpCell){ CP_NAC, MINIC_TYPE_INT, 0 };
        break;
    }
    case TAC_INSN_READ_BYTE:
    case TAC_INSN_LOAD_MEM:
        /* 输入/内存读取的结果不可预测，也不得向其中传播常量；
           StoreMem/WriteByte/Print* 不定义结果，无需更新状态 */
        if (has_result)
            st[result_slot] = (CpCell){ CP_NAC, MINIC_TYPE_INT, 0 };
        break;
    default:
        break;
    }
}

static bool cp_run(TacProgram *tac,
                   const Cfg *cfg,
                   size_t temp_count,
                   OptimizationReport *report) {
    size_t block_count = cfg->block_count;
    size_t n = temp_count + tac->variable_count;
    if (n == 0 || block_count == 0)
        return true;

    CpContext ctx;
    ctx.tac = tac;
    ctx.temp_count = temp_count;
    ctx.var_count = tac->variable_count;
    ctx.n = n;
    ctx.constant_propagations = 0;
    ctx.in_state = calloc(block_count * n, sizeof(CpCell));
    ctx.out_state = calloc(block_count * n, sizeof(CpCell));
    bool *in_queue = calloc(block_count, sizeof(bool));
    size_t queue_cap = 2 * block_count + 16;
    size_t *queue = malloc(queue_cap * sizeof(size_t));
    if (!ctx.in_state || !ctx.out_state || !in_queue || !queue) {
        free(ctx.in_state);
        free(ctx.out_state);
        free(in_queue);
        free(queue);
        return false;
    }

    /* 工作列表：所有基本块入队，只做抽象状态迭代（不改写指令），
       避免用未收敛的汇合信息提前替换操作数 */
    size_t head = 0, tail = 0;
    for (size_t b = 0; b < block_count; b++) {
        queue[tail++] = b;
        in_queue[b] = true;
    }
    while (head < tail) {
        size_t b = queue[head++ % queue_cap];
        in_queue[b] = false;
        const CfgBlock *block = &cfg->blocks[b];

        /* in[B] = 汇合所有前驱的 out[P]（ENTRY 无前驱状态） */
        CpCell *in_row = &ctx.in_state[b * n];
        bool first = true;
        for (size_t p = 0; p < block->predecessor_count; p++) {
            size_t pred = block->predecessors[p].node;
            if (pred == cfg->entry_node)
                continue;
            const CpCell *out_row = &ctx.out_state[pred * n];
            if (first) {
                memcpy(in_row, out_row, n * sizeof(CpCell));
                first = false;
            } else {
                for (size_t i = 0; i < n; i++)
                    in_row[i] = cp_join(in_row[i], out_row[i]);
            }
        }
        if (first)
            memset(in_row, 0, n * sizeof(CpCell)); /* 无前驱：全 TOP */

        /* 顺序应用块内转移 */
        CpCell *st = malloc(n * sizeof(CpCell));
        if (!st)
            goto fail;
        memcpy(st, in_row, n * sizeof(CpCell));
        for (size_t k = 0; k < block->instruction_count; k++) {
            const TacInstruction *insn =
                &tac->instructions[block->instruction_indices[k]];
            cp_update_state(&ctx, insn, st);
        }
        CpCell *out_row = &ctx.out_state[b * n];
        bool changed = false;
        for (size_t i = 0; i < n; i++) {
            if (!cp_cell_equal(out_row[i], st[i])) {
                out_row[i] = st[i];
                changed = true;
            }
        }
        free(st);
        if (changed) {
            for (size_t s = 0; s < block->successor_count; s++) {
                size_t next = block->successors[s].node;
                if (next != cfg->exit_node && !in_queue[next]) {
                    queue[tail++ % queue_cap] = next;
                    in_queue[next] = true;
                }
            }
        }
    }

    /* 不动点达成后，用最终状态做一轮操作数替换 */
    for (size_t b = 0; b < block_count; b++) {
        const CfgBlock *block = &cfg->blocks[b];
        CpCell *st = malloc(n * sizeof(CpCell));
        if (!st)
            goto fail;
        memcpy(st, &ctx.in_state[b * n], n * sizeof(CpCell));
        for (size_t k = 0; k < block->instruction_count; k++) {
            TacInstruction *insn =
                &tac->instructions[block->instruction_indices[k]];
            switch (insn->opcode) {
            case TAC_INSN_BINARY:
                cp_replace_operand(&ctx, &insn->op1, st);
                cp_replace_operand(&ctx, &insn->op2, st);
                break;
            case TAC_INSN_UNARY:
                cp_replace_operand(&ctx, &insn->op1, st);
                break;
            case TAC_INSN_COPY:
                cp_replace_operand(&ctx, &insn->op1, st);
                if (insn->op1.kind == TAC_OPERAND_CONST_INT ||
                    insn->op1.kind == TAC_OPERAND_CONST_BOOL) {
                    insn->opcode = TAC_INSN_CONST;
                }
                break;
            case TAC_INSN_CJMP:
                cp_replace_operand(&ctx, &insn->op1, st);
                break;
            default:
                break;
            }
            cp_update_state(&ctx, insn, st);
        }
        free(st);
    }

    report->constant_propagations += ctx.constant_propagations;
    free(ctx.in_state);
    free(ctx.out_state);
    free(in_queue);
    free(queue);
    return true;

fail:
    free(ctx.in_state);
    free(ctx.out_state);
    free(in_queue);
    free(queue);
    return false;
}

/* 操作数若是字面常量，返回其值。 */
static bool literal_const_value(const TacOperand *operand, ConstValue *out) {
    if (operand->kind == TAC_OPERAND_CONST_INT) {
        out->value = (CpCell){ CP_CONST, MINIC_TYPE_INT, operand->as.int_value };
        out->is_const = true;
        return true;
    }
    if (operand->kind == TAC_OPERAND_CONST_BOOL) {
        out->value = (CpCell){ CP_CONST, MINIC_TYPE_BOOL,
                               operand->as.bool_value ? 1 : 0 };
        out->is_const = true;
        return true;
    }
    return false;
}

/* ---------------- 常量折叠（规格 8） ---------------- */

static void fold_constants(TacProgram *tac, OptimizationReport *report) {
    for (size_t i = 0; i < tac->instruction_count; i++) {
        TacInstruction *insn = &tac->instructions[i];
        if (insn->opcode == TAC_INSN_BINARY) {
            ConstValue l, r, folded;
            if (!literal_const_value(&insn->op1, &l) ||
                !literal_const_value(&insn->op2, &r))
                continue;
            if (eval_binary(insn->operator, l, r, &folded)) {
                insn->opcode = TAC_INSN_CONST;
                insn->operator = 0;
                insn->op1 = const_operand_from(folded.value.type,
                                               folded.value.value);
                insn->op2 = TAC_NO_OPERAND;
                insn->op3 = TAC_NO_OPERAND;
                report->constant_folds++;
            }
            /* 除零或溢出：不折叠，保留原运算 */
        } else if (insn->opcode == TAC_INSN_UNARY) {
            ConstValue v, folded;
            if (!literal_const_value(&insn->op1, &v))
                continue;
            if (eval_unary(insn->operator, v, &folded)) {
                insn->opcode = TAC_INSN_CONST;
                insn->operator = 0;
                insn->op1 = const_operand_from(folded.value.type,
                                               folded.value.value);
                insn->op2 = TAC_NO_OPERAND;
                insn->op3 = TAC_NO_OPERAND;
                report->constant_folds++;
            }
        }
    }
}

/* ---------------- 条件分支化简（规格 10） ---------------- */

static void simplify_branches(TacProgram *tac, OptimizationReport *report) {
    for (size_t i = 0; i < tac->instruction_count; i++) {
        TacInstruction *insn = &tac->instructions[i];
        if (insn->opcode == TAC_INSN_CJMP &&
            insn->op1.kind == TAC_OPERAND_CONST_BOOL) {
            /* Cjmp(true, L1, L2) -> Jmp L1；Cjmp(false, L1, L2) -> Jmp L2。
               原错误检查位于前序指令，此处只改条件跳转本身。 */
            TacOperand taken = insn->op1.as.bool_value ? insn->op2 : insn->op3;
            insn->opcode = TAC_INSN_JMP;
            insn->op1 = taken;
            insn->op2 = TAC_NO_OPERAND;
            insn->op3 = TAC_NO_OPERAND;
            report->branches_simplified++;
        }
    }
}

/* ---------------- 指令表压缩 ---------------- */

static bool compact_instructions(TacProgram *tac,
                                 const bool *keep,
                                 size_t keep_count) {
    size_t alloc_count = keep_count ? keep_count : 1;
    TacInstruction *shrunk = malloc(alloc_count * sizeof(TacInstruction));
    if (!shrunk)
        return false;
    size_t out = 0;
    for (size_t i = 0; i < tac->instruction_count; i++) {
        if (keep[i])
            shrunk[out++] = tac->instructions[i];
    }
    free(tac->instructions);
    tac->instructions = shrunk;
    tac->instruction_count = keep_count;
    tac->instruction_capacity = alloc_count;
    return true;
}

/* ---------------- 不可达代码消除（规格 10） ---------------- */

static bool eliminate_unreachable(TacProgram *tac, OptimizationReport *report) {
    Cfg *cfg = NULL;
    if (!cfg_build(tac, &cfg, NULL))
        return false;
    bool *unreachable = cfg_unreachable_nodes(cfg);
    if (!unreachable) {
        cfg_destroy(cfg);
        return false;
    }
    size_t block_count = cfg->block_count;

    bool *keep = malloc((tac->instruction_count ? tac->instruction_count : 1) * sizeof(bool));
    bool *label_used = calloc(tac->label_count ? tac->label_count : 1, sizeof(bool));
    if (!keep || !label_used) {
        free(keep);
        free(label_used);
        free(unreachable);
        cfg_destroy(cfg);
        return false;
    }

    bool any_unreachable = false;
    for (size_t b = 0; b < block_count; b++) {
        if (unreachable[b])
            any_unreachable = true;
    }

    /* 未被任何跳转引用的 Label 也可以移除（规格：重新检查标号引用） */
    for (size_t i = 0; i < tac->instruction_count; i++) {
        const TacInstruction *insn = &tac->instructions[i];
        if (insn->opcode == TAC_INSN_JMP)
            label_used[insn->op1.as.index] = true;
        else if (insn->opcode == TAC_INSN_CJMP) {
            label_used[insn->op2.as.index] = true;
            label_used[insn->op3.as.index] = true;
        }
    }

    /* 不可达块内的指令删除 */
    bool changed = false;
    size_t keep_count = 0;
    for (size_t i = 0; i < tac->instruction_count; i++) {
        keep[i] = true;
    }
    if (any_unreachable) {
        for (size_t b = 0; b < block_count; b++) {
            if (!unreachable[b])
                continue;
            report->unreachable_blocks_removed++;
            for (size_t k = 0; k < cfg->blocks[b].instruction_count; k++)
                keep[cfg->blocks[b].instruction_indices[k]] = false;
        }
        changed = true;
    }
    for (size_t i = 0; i < tac->instruction_count; i++) {
        const TacInstruction *insn = &tac->instructions[i];
        if (insn->opcode == TAC_INSN_LABEL && keep[i] &&
            !label_used[insn->op1.as.index]) {
            keep[i] = false;
            changed = true;
        }
        if (keep[i])
            keep_count++;
    }

    bool ok = true;
    if (changed)
        ok = compact_instructions(tac, keep, keep_count);
    free(keep);
    free(unreachable);
    free(label_used);
    cfg_destroy(cfg);
    return ok;
}

/* ---------------- 活跃变量分析与死亡临时变量消除（规格 11） ---------------- */

static void collect_uses(const TacProgram *tac,
                         const TacInstruction *insn,
                         size_t temp_count,
                         size_t *slots,
                         size_t *count) {
    *count = 0;
    const TacOperand *reads[3];
    size_t read_count = 0;
    switch (insn->opcode) {
    case TAC_INSN_BINARY:
        reads[read_count++] = &insn->op1;
        reads[read_count++] = &insn->op2;
        break;
    case TAC_INSN_UNARY:
    case TAC_INSN_COPY:
    case TAC_INSN_WRITE_BYTE:
    case TAC_INSN_PRINT_INT:
    case TAC_INSN_PRINT_BOOL:
        reads[read_count++] = &insn->op1;
        break;
    case TAC_INSN_LOAD_MEM:
        reads[read_count++] = &insn->op1;
        break;
    case TAC_INSN_STORE_MEM:
        reads[read_count++] = &insn->op1;
        reads[read_count++] = &insn->op2;
        break;
    case TAC_INSN_CJMP:
        reads[read_count++] = &insn->op1;
        break;
    default:
        break;
    }
    for (size_t i = 0; i < read_count; i++) {
        size_t slot;
        if (operand_slot(tac, reads[i], temp_count, &slot))
            slots[(*count)++] = slot;
    }
}

static bool eliminate_dead_temporaries(TacProgram *tac,
                                       OptimizationReport *report) {
    Cfg *cfg = NULL;
    if (!cfg_build(tac, &cfg, NULL))
        return false;
    size_t block_count = cfg->block_count;
    size_t temp_count = tac->temporary_count;
    size_t n = temp_count + tac->variable_count;
    if (block_count == 0) {
        cfg_destroy(cfg);
        return true;
    }
    size_t cells = n ? n : 1;

    uint8_t *in_live = calloc(block_count * cells, sizeof(uint8_t));
    uint8_t *out_live = calloc(block_count * cells, sizeof(uint8_t));
    bool *in_queue = calloc(block_count, sizeof(bool));
    size_t *queue = malloc((2 * block_count + 16) * sizeof(size_t));
    if (!in_live || !out_live || !in_queue || !queue) {
        free(in_live);
        free(out_live);
        free(in_queue);
        free(queue);
        cfg_destroy(cfg);
        return false;
    }

    /* 后向工作列表：out[B] = 所有后继 in[S] 的并集 */
    size_t head = 0, tail = 0;
    for (size_t b = 0; b < block_count; b++) {
        queue[tail++] = b;
        in_queue[b] = true;
    }
    while (head < tail) {
        size_t b = queue[head++ % (2 * block_count + 16)];
        in_queue[b] = false;
        const CfgBlock *block = &cfg->blocks[b];
        uint8_t *out_row = &out_live[b * n];
        for (size_t s = 0; s < block->successor_count; s++) {
            size_t next = block->successors[s].node;
            if (next == cfg->exit_node)
                continue;
            const uint8_t *in_row = &in_live[next * n];
            for (size_t i = 0; i < n; i++)
                out_row[i] |= in_row[i];
        }
        /* in[B] = 逆序转移 out[B] */
        uint8_t *live = calloc(cells, sizeof(uint8_t));
        if (!live) {
            free(in_live);
            free(out_live);
            free(in_queue);
            free(queue);
            cfg_destroy(cfg);
            return false;
        }
        if (n > 0)
            memcpy(live, out_row, n * sizeof(uint8_t));
        for (size_t k = block->instruction_count; k-- > 0;) {
            const TacInstruction *insn =
                &tac->instructions[block->instruction_indices[k]];
            size_t def_slot;
            bool has_def = operand_slot(tac, &insn->result,
                                        temp_count, &def_slot);
            if (has_def)
                live[def_slot] = 0;
            size_t uses[3], use_count;
            collect_uses(tac, insn, temp_count, uses, &use_count);
            for (size_t u = 0; u < use_count; u++)
                live[uses[u]] = 1;
        }
        uint8_t *in_row = &in_live[b * n];
        bool changed = false;
        for (size_t i = 0; i < n; i++) {
            if (in_row[i] != live[i]) {
                in_row[i] = live[i];
                changed = true;
            }
        }
        free(live);
        if (changed) {
            for (size_t p = 0; p < block->predecessor_count; p++) {
                size_t pred = block->predecessors[p].node;
                if (pred != cfg->entry_node && !in_queue[pred]) {
                    queue[tail++ % (2 * block_count + 16)] = pred;
                    in_queue[pred] = true;
                }
            }
        }
    }

    /* 删除死亡临时变量：逆序扫描，条件为规格 11.2 的全部四条 */
    bool *keep = malloc((tac->instruction_count ? tac->instruction_count : 1) * sizeof(bool));
    if (!keep) {
        free(in_live);
        free(out_live);
        free(in_queue);
        free(queue);
        cfg_destroy(cfg);
        return false;
    }
    bool changed = false;
    size_t keep_count = 0;
    for (size_t b = 0; b < block_count; b++) {
        const CfgBlock *block = &cfg->blocks[b];
        uint8_t *live = calloc(cells, sizeof(uint8_t));
        if (!live) {
            free(keep);
            free(in_live);
            free(out_live);
            free(in_queue);
            free(queue);
            cfg_destroy(cfg);
            return false;
        }
        if (n > 0)
            memcpy(live, &out_live[b * n], n * sizeof(uint8_t));
        for (size_t k = block->instruction_count; k-- > 0;) {
            size_t idx = block->instruction_indices[k];
            const TacInstruction *insn = &tac->instructions[idx];
            size_t def_slot;
            bool has_def = operand_slot(tac, &insn->result,
                                        temp_count, &def_slot);
            bool dead = insn->opcode <= TAC_INSN_COPY &&
                        has_def &&
                        insn->result.kind == TAC_OPERAND_TEMPORARY &&
                        !live[def_slot] &&
                        !tac_instruction_may_trap(insn);
            if (dead) {
                keep[idx] = false;
                report->dead_temporary_instructions_removed++;
                changed = true;
            } else {
                keep[idx] = true;
                keep_count++;
                if (has_def)
                    live[def_slot] = 0;
                size_t uses[3], use_count;
                collect_uses(tac, insn, temp_count, uses, &use_count);
                for (size_t u = 0; u < use_count; u++)
                    live[uses[u]] = 1;
            }
        }
        free(live);
    }
    /* 虚拟 ENTRY/EXIT 块没有指令，无需处理 */

    bool ok = true;
    if (changed)
        ok = compact_instructions(tac, keep, keep_count);
    free(keep);
    free(in_live);
    free(out_live);
    free(in_queue);
    free(queue);
    cfg_destroy(cfg);
    return ok;
}

/* ---------------- 优化总流程（规格 7） ---------------- */

#define OPT_MAX_ROUNDS 64

/* 执行一轮优化；成功返回 true 并通过 *changed_out 报告本轮是否有变化。 */
static bool opt_round(TacProgram *work,
                      OptimizationReport *report,
                      DiagnosticList *diagnostics,
                      bool *changed_out) {
    bool changed = false;

    /* 1. 构建 CFG */
    Cfg *cfg = NULL;
    if (!cfg_build(work, &cfg, diagnostics))
        return false;

    /* 2. 常量传播（CFG 上前向数据流） */
    if (!cp_run(work, cfg, work->temporary_count, report)) {
        cfg_destroy(cfg);
        diag_report(diagnostics, DIAG_IR, (SourceSpan){NULL, 0, 0, 0, 0},
                    "内部错误：常量传播内存分配失败");
        return false;
    }
    cfg_destroy(cfg);

    /* 3. 常量折叠 */
    size_t before = report->constant_folds;
    fold_constants(work, report);
    if (report->constant_folds != before)
        changed = true;

    /* 4. 条件分支化简 */
    before = report->branches_simplified;
    simplify_branches(work, report);
    if (report->branches_simplified != before)
        changed = true;

    /* 5. 不可达代码消除（分支化简后重建可达性） */
    size_t insns_before = work->instruction_count;
    size_t blocks_before = report->unreachable_blocks_removed;
    if (!eliminate_unreachable(work, report)) {
        diag_report(diagnostics, DIAG_IR, (SourceSpan){NULL, 0, 0, 0, 0},
                             "内部错误：不可达代码消除失败");
        return false;
    }
    if (work->instruction_count != insns_before ||
        report->unreachable_blocks_removed != blocks_before)
        changed = true;

    /* 6. 活跃变量分析与死亡临时变量消除 */
    insns_before = work->instruction_count;
    size_t dead_before = report->dead_temporary_instructions_removed;
    if (!eliminate_dead_temporaries(work, report)) {
        diag_report(diagnostics, DIAG_IR, (SourceSpan){NULL, 0, 0, 0, 0},
                             "内部错误：死亡临时变量消除失败");
        return false;
    }
    if (work->instruction_count != insns_before ||
        report->dead_temporary_instructions_removed != dead_before)
        changed = true;

    /* 7. 轮末重新构建 CFG（下一轮输入），同时验证标号仍合法 */
    cfg = NULL;
    if (!cfg_build(work, &cfg, diagnostics))
        return false;
    cfg_destroy(cfg);
    *changed_out = changed;
    return true;
}

bool tac_optimize(const TacProgram *input,
                  TacProgram **out_optimized,
                  OptimizationReport **out_report,
                  DiagnosticList *diagnostics) {
    if (!input || !out_optimized || !out_report) {
        if (diagnostics)
            diag_report(diagnostics, DIAG_IR, (SourceSpan){NULL, 0, 0, 0, 0},
                                 "内部错误：tac_optimize 输入不完整");
        return false;
    }
    if (!tac_validate(input, diagnostics))
        return false;

    OptimizationReport *report = calloc(1, sizeof(OptimizationReport));
    TacProgram *work = malloc(sizeof(TacProgram));
    if (!report || !work) {
        free(report);
        free(work);
        return false;
    }
    if (!tac_program_clone(input, work)) {
        free(report);
        free(work);
        return false;
    }

    Cfg *initial = NULL;
    if (cfg_build(input, &initial, diagnostics)) {
        report->blocks_before = initial->block_count;
        cfg_destroy(initial);
    }

    report->instructions_before = input->instruction_count;

    bool changed = true;
    while (changed && report->rounds < OPT_MAX_ROUNDS) {
        report->rounds++;
        if (!opt_round(work, report, diagnostics, &changed)) {
            tac_program_destroy(work);
            free(work);
            free(report);
            return false;
        }
    }

    if (!tac_validate(work, diagnostics)) {
        tac_program_destroy(work);
        free(work);
        free(report);
        return false;
    }
    Cfg *final_cfg = NULL;
    if (cfg_build(work, &final_cfg, NULL)) {
        report->blocks_after = final_cfg->block_count;
        cfg_destroy(final_cfg);
    }
    report->instructions_after = work->instruction_count;

    *out_optimized = work;
    *out_report = report;
    return true;
}

void optimization_report_print_json(const OptimizationReport *report, FILE *out) {
    fprintf(out,
            "{\n"
            "  \"instructions_before\": %zu,\n"
            "  \"instructions_after\": %zu,\n"
            "  \"blocks_before\": %zu,\n"
            "  \"blocks_after\": %zu,\n"
            "  \"constant_folds\": %zu,\n"
            "  \"constant_propagations\": %zu,\n"
            "  \"branches_simplified\": %zu,\n"
            "  \"unreachable_blocks_removed\": %zu,\n"
            "  \"dead_temporary_instructions_removed\": %zu,\n"
            "  \"rounds\": %zu\n"
            "}\n",
            report->instructions_before, report->instructions_after,
            report->blocks_before, report->blocks_after,
            report->constant_folds, report->constant_propagations,
            report->branches_simplified, report->unreachable_blocks_removed,
            report->dead_temporary_instructions_removed, report->rounds);
}
