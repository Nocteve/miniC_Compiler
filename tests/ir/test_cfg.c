/* CFG 单元测试：基本块边界、前驱后继、真假边、循环回边、不可达块、序列化。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ir_support.h"

static Cfg *build_ok(const TacProgram *tac) {
    DiagnosticList diagnostics;
    ir_diag_init(&diagnostics);
    Cfg *cfg = NULL;
    CHECK(cfg_build(tac, &cfg, &diagnostics));
    CHECK(diag_count(&diagnostics) == 0);
    return cfg;
}

static bool edge_exists(const CfgBlock *block, size_t target, CfgEdgeKind kind) {
    for (size_t i = 0; i < block->successor_count; i++)
        if (block->successors[i].node == target && block->successors[i].kind == kind)
            return true;
    return false;
}

static TacProgram *generate_tac(AstProgram *program) {
    SemanticInfo *semantic = ir_semantic(program);
    if (!semantic)
        return NULL;
    DiagnosticList diagnostics;
    ir_diag_init(&diagnostics);
    TacProgram *tac = NULL;
    CHECK(tac_generate(program, semantic, &tac, &diagnostics));
    return tac;
}

static void test_linear_blocks(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    ir_emit_const(&builder, v1, tac_const_int(5));
    ir_emit_copy(&builder, v1, v1);

    Cfg *cfg = build_ok(&builder.prog);
    CHECK(cfg->block_count == 1);
    CHECK(cfg->entry_node == 1 && cfg->exit_node == 2);
    CHECK(cfg->blocks[0].instruction_count == 2);
    /* ENTRY -> B0 -> EXIT */
    CHECK(edge_exists(&cfg->blocks[cfg->entry_node], 0, CFG_EDGE_JUMP));
    CHECK(cfg->blocks[0].predecessor_count == 1);
    CHECK(edge_exists(&cfg->blocks[0], cfg->exit_node, CFG_EDGE_FALLTHROUGH));
    CHECK(cfg->blocks[cfg->exit_node].predecessor_count == 1);
    cfg_destroy(cfg);
    ir_tac_destroy(&builder);
}

static TacProgram *generate_if_else(void) {
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(1)),
        ir_decl("c", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_if(ir_var("c", MINIC_TYPE_BOOL),
              ir_block2(ir_assign("a", ir_int(2)), NULL),
              ir_block2(ir_assign("a", ir_int(3)), NULL)),
    };
    return generate_tac(ir_program(ir_block(items, 3)));
}

static void test_if_else_edges(void) {
    /* v1 = 1; v2 = true; Cjmp(v2,L1,L2); L1: v1=2; Jmp L3; L2: v1=3; L3: */
    TacProgram *tac = generate_if_else();
    if (!tac)
        return;
    Cfg *cfg = build_ok(tac);
    CHECK(cfg->block_count == 4);
    /* B0 以 Cjmp 结束：真分支 B1、假分支 B2 */
    CHECK(cfg->blocks[0].instruction_count == 3);
    CHECK(edge_exists(&cfg->blocks[0], 1, CFG_EDGE_TRUE));
    CHECK(edge_exists(&cfg->blocks[0], 2, CFG_EDGE_FALSE));
    /* B1 以 Jmp 结束：只连 B3 */
    CHECK(cfg->blocks[1].instruction_count == 3);
    CHECK(cfg->blocks[1].successor_count == 1);
    CHECK(edge_exists(&cfg->blocks[1], 3, CFG_EDGE_JUMP));
    /* B2 顺序后继 B3 */
    CHECK(edge_exists(&cfg->blocks[2], 3, CFG_EDGE_FALLTHROUGH));
    /* B3 无后继指令：连 EXIT */
    CHECK(cfg->blocks[3].instruction_count == 1);
    CHECK(edge_exists(&cfg->blocks[3], cfg->exit_node, CFG_EDGE_FALLTHROUGH));
    CHECK(cfg->blocks[3].predecessor_count == 2);
    CHECK(!cfg_is_back_edge(cfg, 0, 1));
    cfg_destroy(cfg);
    tac_program_destroy(tac);
    free(tac);
}

static void test_while_back_edge(void) {
    AstNode *items[] = {
        ir_decl("n", MINIC_TYPE_INT, ir_int(5)),
        ir_while(ir_binary(AST_BIN_GT, ir_var("n", MINIC_TYPE_INT), ir_int(0)),
                 ir_block2(ir_assign("n",
                                     ir_binary(AST_BIN_SUB,
                                               ir_var("n", MINIC_TYPE_INT),
                                               ir_int(1))), NULL)),
    };
    TacProgram *tac = generate_tac(ir_program(ir_block(items, 2)));
    if (!tac)
        return;
    Cfg *cfg = build_ok(tac);
    /* v1=5 独占 B0；Label L1 是跳转目标，自成 B1 */
    CHECK(cfg->block_count == 4);
    /* B1: L1:; t1=v1>0; Cjmp(t1,L2,L3) —— 真分支 B2，假分支 B3 */
    CHECK(cfg->blocks[1].instruction_count == 3);
    CHECK(edge_exists(&cfg->blocks[1], 2, CFG_EDGE_TRUE));
    CHECK(edge_exists(&cfg->blocks[1], 3, CFG_EDGE_FALSE));
    /* B2: L2:; t2=v1-1; v1=t2; Jmp L1 —— 循环回边到 B1 */
    CHECK(cfg->blocks[2].instruction_count == 4);
    CHECK(edge_exists(&cfg->blocks[2], 1, CFG_EDGE_JUMP));
    CHECK(cfg_is_back_edge(cfg, 2, 1));
    CHECK(!cfg_is_back_edge(cfg, 1, 2));
    /* B3: L3: —— 连 EXIT */
    CHECK(edge_exists(&cfg->blocks[3], cfg->exit_node, CFG_EDGE_FALLTHROUGH));
    cfg_destroy(cfg);
    tac_program_destroy(tac);
    free(tac);
}

static void test_unreachable(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand l1 = ir_tac_label(&builder);
    TacOperand l2 = ir_tac_label(&builder);
    ir_emit_const(&builder, v1, tac_const_int(1));
    ir_emit_jmp(&builder, l2);
    ir_emit_const(&builder, v1, tac_const_int(2)); /* 紧跟 Jmp：新块起点 */
    ir_emit_label(&builder, l1);                   /* L1 未被引用：不单独成块 */
    ir_emit_label(&builder, l2);
    ir_emit_const(&builder, v1, tac_const_int(3));

    Cfg *cfg = build_ok(&builder.prog);
    CHECK(cfg->block_count == 3);
    bool *unreachable = cfg_unreachable_nodes(cfg);
    CHECK(unreachable != NULL);
    CHECK(!unreachable[0]);
    CHECK(unreachable[1]); /* Jmp 之后的块不可达 */
    CHECK(!unreachable[2]);
    CHECK(!unreachable[cfg->entry_node]);
    CHECK(!unreachable[cfg->exit_node]);
    free(unreachable);
    cfg_destroy(cfg);
    ir_tac_destroy(&builder);
}

static void test_label_block_lookup(void) {
    TacProgram *tac = generate_if_else();
    if (!tac)
        return;
    Cfg *cfg = build_ok(tac);
    /* L1 -> B1，L2 -> B2，L3 -> B3（标号编号从 0 起，L1 即 index 0） */
    CHECK(cfg_label_block(cfg, 0) == 1);
    CHECK(cfg_label_block(cfg, 1) == 2);
    CHECK(cfg_label_block(cfg, 2) == 3);
    cfg_destroy(cfg);
    tac_program_destroy(tac);
    free(tac);
}

static char *read_all(FILE *file) {
    size_t size = 1 << 16, used = 0;
    char *buffer = malloc(size);
    size_t n;
    while ((n = fread(buffer + used, 1, size - used - 1, file)) > 0) {
        used += n;
        if (used + 1 >= size) {
            size *= 2;
            buffer = realloc(buffer, size);
        }
    }
    buffer[used] = '\0';
    return buffer;
}

static void test_json_output(void) {
    TacProgram *tac = generate_if_else();
    if (!tac)
        return;
    Cfg *cfg = build_ok(tac);
    FILE *file = tmpfile();
    CHECK(file != NULL);
    cfg_print_json(cfg, file);
    rewind(file);
    char *json = read_all(file);
    fclose(file);
    CHECK(strstr(json, "\"entry\": \"ENTRY\"") != NULL);
    CHECK(strstr(json, "\"block_id\": \"B0\"") != NULL);
    CHECK(strstr(json, "\"kind\": \"true\"") != NULL);
    CHECK(strstr(json, "\"kind\": \"false\"") != NULL);
    CHECK(strstr(json, "\"kind\": \"jump\"") != NULL);
    CHECK(strstr(json, "\"kind\": \"fallthrough\"") != NULL);
    free(json);
    cfg_destroy(cfg);
    tac_program_destroy(tac);
    free(tac);
}

static void test_svg_output(void) {
    TacProgram *tac = generate_if_else();
    if (!tac)
        return;
    Cfg *cfg = build_ok(tac);
    FILE *file = tmpfile();
    CHECK(file != NULL);
    cfg_print_svg(cfg, file);
    rewind(file);
    char *svg = read_all(file);
    fclose(file);
    CHECK(strstr(svg, "<svg") != NULL);
    CHECK(strstr(svg, "B0") != NULL);
    CHECK(strstr(svg, "Cjmp") != NULL);
    free(svg);
    cfg_destroy(cfg);
    tac_program_destroy(tac);
    free(tac);
}

static void test_asymmetric_if_else_not_back_edge(void) {
    /* 非对称 if-else：then 直接跳汇合块，else 内再嵌套 if-else，
     * 所有前向汇合边均不得被误判为循环回边。 */
    AstNode *inner_if = ir_if(
        ir_var("c2", MINIC_TYPE_BOOL),
        ir_block2(ir_assign("a", ir_int(2)), NULL),
        ir_block2(ir_assign("a", ir_int(3)), NULL));
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(0)),
        ir_decl("c1", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_decl("c2", MINIC_TYPE_BOOL, ir_bool(false)),
        ir_if(ir_var("c1", MINIC_TYPE_BOOL),
              ir_block2(ir_assign("a", ir_int(1)), NULL),
              ir_block2(inner_if, NULL)),
    };
    TacProgram *tac = generate_tac(ir_program(ir_block(items, 4)));
    if (!tac)
        return;
    Cfg *cfg = build_ok(tac);
    for (size_t u = 0; u < cfg->block_count + 2; u++) {
        for (size_t k = 0; k < cfg->blocks[u].successor_count; k++) {
            size_t v = cfg->blocks[u].successors[k].node;
            CHECK(!cfg_is_back_edge(cfg, u, v));
        }
    }
    cfg_destroy(cfg);
    tac_program_destroy(tac);
    free(tac);
}

static void test_empty_program_cfg(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    Cfg *cfg = build_ok(&builder.prog);
    CHECK(cfg->block_count == 0);
    CHECK(edge_exists(&cfg->blocks[cfg->entry_node], cfg->exit_node, CFG_EDGE_FALLTHROUGH));
    bool *unreachable = cfg_unreachable_nodes(cfg);
    CHECK(unreachable != NULL);
    CHECK(!unreachable[cfg->entry_node]);
    CHECK(!unreachable[cfg->exit_node]);
    free(unreachable);
    cfg_destroy(cfg);
    ir_tac_destroy(&builder);
}

int main(void) {
    test_linear_blocks();
    test_if_else_edges();
    test_while_back_edge();
    test_unreachable();
    test_label_block_lookup();
    test_json_output();
    test_svg_output();
    test_asymmetric_if_else_not_back_edge();
    test_empty_program_cfg();
    return ir_test_summary() ? 1 : 0;
}
