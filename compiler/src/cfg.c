#include "minic/cfg.h"

#include <stdlib.h>
#include <string.h>

const CfgEdgeInfo CFG_EDGE_INFOS[4] = {
    { "fallthrough", CFG_EDGE_FALLTHROUGH },
    { "jump", CFG_EDGE_JUMP },
    { "true", CFG_EDGE_TRUE },
    { "false", CFG_EDGE_FALSE }
};

static bool cfg_add_edge(CfgBlock *from, CfgBlock *to, CfgEdgeKind kind) {
    CfgEdge *grown = realloc(from->successors,
                             (from->successor_count + 1) * sizeof(CfgEdge));
    if (!grown)
        return false;
    from->successors = grown;
    from->successors[from->successor_count].node = to->block_id;
    from->successors[from->successor_count].kind = kind;
    from->successor_count++;

    grown = realloc(to->predecessors,
                    (to->predecessor_count + 1) * sizeof(CfgEdge));
    if (!grown)
        return false;
    to->predecessors = grown;
    to->predecessors[to->predecessor_count].node = from->block_id;
    to->predecessors[to->predecessor_count].kind = kind;
    to->predecessor_count++;
    return true;
}

bool cfg_build(const TacProgram *tac, Cfg **out_cfg, DiagnosticList *diagnostics) {
    if (!tac || !out_cfg) {
        if (diagnostics)
            diag_report(diagnostics, DIAG_IR, (SourceSpan){NULL, 0, 0, 0, 0},
                                 "内部错误：cfg_build 输入不完整");
        return false;
    }

    const size_t n = tac->instruction_count;

    /* 收集被跳转引用的标号（只有跳转目标处的 Label 才是基本块起点） */
    bool *label_referenced = calloc(tac->label_count ? tac->label_count : 1, sizeof(bool));
    bool *leader = calloc(n ? n : 1, sizeof(bool));
    if (!label_referenced || !leader) {
        free(label_referenced);
        free(leader);
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const TacInstruction *insn = &tac->instructions[i];
        if (insn->opcode == TAC_INSN_JMP)
            label_referenced[insn->op1.as.index] = true;
        else if (insn->opcode == TAC_INSN_CJMP) {
            label_referenced[insn->op2.as.index] = true;
            label_referenced[insn->op3.as.index] = true;
        }
    }

    if (n > 0)
        leader[0] = true;
    for (size_t i = 0; i < n; i++) {
        const TacInstruction *insn = &tac->instructions[i];
        if (insn->opcode == TAC_INSN_LABEL && label_referenced[insn->op1.as.index])
            leader[i] = true;
        if ((insn->opcode == TAC_INSN_JMP || insn->opcode == TAC_INSN_CJMP) &&
            i + 1 < n)
            leader[i + 1] = true;
    }

    /* 按原指令顺序编号 B0、B1、... */
    size_t block_count = 0;
    for (size_t i = 0; i < n; i++)
        if (leader[i])
            block_count++;
    if (n == 0)
        block_count = 0;

    Cfg *cfg = calloc(1, sizeof(Cfg));
    if (!cfg) {
        free(label_referenced);
        free(leader);
        return false;
    }
    cfg->tac = tac;
    cfg->block_count = block_count;
    cfg->entry_node = block_count;
    cfg->exit_node = block_count + 1;
    cfg->blocks = calloc(block_count + 2, sizeof(CfgBlock));
    if (!cfg->blocks) {
        free(cfg);
        free(label_referenced);
        free(leader);
        return false;
    }

    size_t block = 0;
    for (size_t i = 0; i < n; i++) {
        if (!leader[i])
            continue;
        size_t end = i + 1;
        while (end < n && !leader[end])
            end++;
        CfgBlock *b = &cfg->blocks[block];
        b->block_id = (uint32_t)block;
        b->instruction_count = end - i;
        b->instruction_indices = malloc(b->instruction_count * sizeof(uint32_t));
        if (!b->instruction_indices) {
            cfg_destroy(cfg);
            free(label_referenced);
            free(leader);
            return false;
        }
        for (size_t k = i; k < end; k++)
            b->instruction_indices[k - i] = (uint32_t)k;
        block++;
    }
    cfg->blocks[cfg->entry_node].block_id = (uint32_t)cfg->entry_node;
    cfg->blocks[cfg->entry_node].is_entry = true;
    cfg->blocks[cfg->exit_node].block_id = (uint32_t)cfg->exit_node;
    cfg->blocks[cfg->exit_node].is_exit = true;

    /* 标号 -> 基本块 */
    size_t *label_block = malloc((tac->label_count ? tac->label_count : 1) *
                                 sizeof(size_t));
    if (!label_block) {
        cfg_destroy(cfg);
        free(label_referenced);
        free(leader);
        return false;
    }
    for (size_t i = 0; i < tac->label_count; i++)
        label_block[i] = SIZE_MAX;
    for (size_t b = 0; b < block_count; b++) {
        CfgBlock *block_ptr = &cfg->blocks[b];
        for (size_t k = 0; k < block_ptr->instruction_count; k++) {
            const TacInstruction *insn =
                &tac->instructions[block_ptr->instruction_indices[k]];
            if (insn->opcode == TAC_INSN_LABEL &&
                insn->op1.as.index < tac->label_count)
                label_block[insn->op1.as.index] = b;
        }
    }

    bool edges_ok = true;
    if (block_count > 0)
        edges_ok = cfg_add_edge(&cfg->blocks[cfg->entry_node],
                                &cfg->blocks[0], CFG_EDGE_JUMP);
    else
        edges_ok = cfg_add_edge(&cfg->blocks[cfg->entry_node],
                                &cfg->blocks[cfg->exit_node], CFG_EDGE_FALLTHROUGH);
    for (size_t b = 0; b < block_count && edges_ok; b++) {
        CfgBlock *block_ptr = &cfg->blocks[b];
        const TacInstruction *last =
            &tac->instructions[block_ptr->instruction_indices[block_ptr->instruction_count - 1]];
        if (last->opcode == TAC_INSN_JMP) {
            if (label_block[last->op1.as.index] == SIZE_MAX) {
                diag_report(diagnostics, DIAG_IR, last->span,
                                     "IR 错误：跳转目标未定义");
                edges_ok = false;
                break;
            }
            edges_ok = cfg_add_edge(block_ptr,
                                    &cfg->blocks[label_block[last->op1.as.index]],
                                    CFG_EDGE_JUMP);
        } else if (last->opcode == TAC_INSN_CJMP) {
            if (label_block[last->op2.as.index] == SIZE_MAX ||
                label_block[last->op3.as.index] == SIZE_MAX) {
                diag_report(diagnostics, DIAG_IR, last->span,
                                     "IR 错误：跳转目标未定义");
                edges_ok = false;
                break;
            }
            edges_ok = cfg_add_edge(block_ptr,
                                    &cfg->blocks[label_block[last->op2.as.index]],
                                    CFG_EDGE_TRUE) &&
                       cfg_add_edge(block_ptr,
                                    &cfg->blocks[label_block[last->op3.as.index]],
                                    CFG_EDGE_FALSE);
        } else if (b + 1 < block_count) {
            edges_ok = cfg_add_edge(block_ptr, &cfg->blocks[b + 1],
                                    CFG_EDGE_FALLTHROUGH);
        } else {
            /* 没有顺序后继的普通块连接程序出口 */
            edges_ok = cfg_add_edge(block_ptr, &cfg->blocks[cfg->exit_node],
                                    CFG_EDGE_FALLTHROUGH);
        }
    }

    free(label_referenced);
    free(leader);
    free(label_block);
    if (!edges_ok) {
        cfg_destroy(cfg);
        return false;
    }
    *out_cfg = cfg;
    return true;
}

void cfg_destroy(Cfg *cfg) {
    if (!cfg)
        return;
    for (size_t i = 0; i < cfg->block_count + 2; i++) {
        free(cfg->blocks[i].instruction_indices);
        free(cfg->blocks[i].successors);
        free(cfg->blocks[i].predecessors);
    }
    free(cfg->blocks);
    free(cfg);
}

size_t cfg_label_block(const Cfg *cfg, uint32_t label_index) {
    for (size_t b = 0; b < cfg->block_count; b++) {
        const CfgBlock *block = &cfg->blocks[b];
        for (size_t k = 0; k < block->instruction_count; k++) {
            const TacInstruction *insn =
                &cfg->tac->instructions[block->instruction_indices[k]];
            if (insn->opcode == TAC_INSN_LABEL && insn->op1.as.index == label_index)
                return b;
        }
    }
    return SIZE_MAX;
}

bool *cfg_unreachable_nodes(const Cfg *cfg) {
    size_t total = cfg->block_count + 2;
    bool *visited = calloc(total, sizeof(bool));
    if (!visited)
        return NULL;
    size_t *stack = malloc(total * sizeof(size_t));
    if (!stack) {
        free(visited);
        return NULL;
    }
    size_t sp = 0;
    stack[sp++] = cfg->entry_node;
    visited[cfg->entry_node] = true;
    while (sp > 0) {
        size_t node = stack[--sp];
        const CfgBlock *block = &cfg->blocks[node];
        for (size_t i = 0; i < block->successor_count; i++) {
            size_t next = block->successors[i].node;
            if (!visited[next]) {
                visited[next] = true;
                stack[sp++] = next;
            }
        }
    }
    free(stack);
    /* 反转：返回从 ENTRY 不可达的节点集合（虚拟节点恒为可达） */
    for (size_t i = 0; i < total; i++)
        visited[i] = !visited[i];
    visited[cfg->entry_node] = false;
    visited[cfg->exit_node] = false;
    return visited;
}

/* 支配关系矩阵（total * total）：dom[u * total + v] 为真当且仅当 u 从 ENTRY 可达且 v 支配 u。 */
static bool *cfg_compute_dominators(const Cfg *cfg) {
    size_t total = cfg->block_count + 2;
    bool *reachable = calloc(total, sizeof(bool));
    size_t *stack = malloc(total * sizeof(size_t));
    bool *dom = calloc(total * total, sizeof(bool));
    if (!reachable || !stack || !dom) {
        free(reachable);
        free(stack);
        free(dom);
        return NULL;
    }

    size_t sp = 0;
    stack[sp++] = cfg->entry_node;
    reachable[cfg->entry_node] = true;
    while (sp > 0) {
        size_t node = stack[--sp];
        const CfgBlock *block = &cfg->blocks[node];
        for (size_t i = 0; i < block->successor_count; i++) {
            size_t next = block->successors[i].node;
            if (!reachable[next]) {
                reachable[next] = true;
                stack[sp++] = next;
            }
        }
    }
    free(stack);

    dom[cfg->entry_node * total + cfg->entry_node] = true;
    for (size_t u = 0; u < total; u++) {
        if (u == cfg->entry_node || !reachable[u])
            continue;
        for (size_t v = 0; v < total; v++)
            dom[u * total + v] = reachable[v];
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t u = 0; u < total; u++) {
            if (u == cfg->entry_node || !reachable[u])
                continue;
            const CfgBlock *block = &cfg->blocks[u];
            for (size_t v = 0; v < total; v++) {
                bool next_val;
                if (v == u) {
                    next_val = true;
                } else if (!reachable[v]) {
                    next_val = false;
                } else {
                    bool has_pred = false;
                    next_val = true;
                    for (size_t p = 0; p < block->predecessor_count; p++) {
                        size_t pred = block->predecessors[p].node;
                        if (!reachable[pred])
                            continue;
                        has_pred = true;
                        if (!dom[pred * total + v]) {
                            next_val = false;
                            break;
                        }
                    }
                    if (!has_pred)
                        next_val = false;
                }
                if (dom[u * total + v] != next_val) {
                    dom[u * total + v] = next_val;
                    changed = true;
                }
            }
        }
    }

    free(reachable);
    return dom;
}

bool cfg_is_back_edge(const Cfg *cfg, size_t from_node, size_t to_node) {
    size_t total = cfg->block_count + 2;
    if (from_node >= total || to_node >= total)
        return false;
    bool *dom = cfg_compute_dominators(cfg);
    if (!dom)
        return false;
    bool back = dom[from_node * total + to_node];
    free(dom);
    return back;
}

/* ---------------- 序列化 ---------------- */

static const char *cfg_node_name(const Cfg *cfg, size_t node, char *buf, size_t size) {
    if (node == cfg->entry_node)
        snprintf(buf, size, "ENTRY");
    else if (node == cfg->exit_node)
        snprintf(buf, size, "EXIT");
    else
        snprintf(buf, size, "B%zu", node);
    return buf;
}

void cfg_print_json(const Cfg *cfg, FILE *out) {
    fprintf(out, "{\n  \"entry\": \"ENTRY\",\n  \"exit\": \"EXIT\",\n  \"blocks\": [\n");
    for (size_t b = 0; b < cfg->block_count + 2; b++) {
        const CfgBlock *block = &cfg->blocks[b];
        char name[16];
        cfg_node_name(cfg, b, name, sizeof(name));
        fprintf(out, "    {\n      \"block_id\": \"%s\",\n      \"instructions\": [",
                name);
        for (size_t k = 0; k < block->instruction_count; k++) {
            fprintf(out, "%s%u", k ? ", " : "",
                    cfg->tac->instructions[block->instruction_indices[k]].instruction_id);
        }
        fprintf(out, "],\n      \"predecessors\": [");
        for (size_t k = 0; k < block->predecessor_count; k++) {
            char pred[16];
            fprintf(out, "%s{\"block\": \"%s\", \"kind\": \"%s\"}",
                    k ? ", " : "",
                    cfg_node_name(cfg, block->predecessors[k].node, pred, sizeof(pred)),
                    CFG_EDGE_INFOS[block->predecessors[k].kind].kind_name);
        }
        fprintf(out, "],\n      \"successors\": [");
        for (size_t k = 0; k < block->successor_count; k++) {
            char succ[16];
            fprintf(out, "%s{\"block\": \"%s\", \"kind\": \"%s\"}",
                    k ? ", " : "",
                    cfg_node_name(cfg, block->successors[k].node, succ, sizeof(succ)),
                    CFG_EDGE_INFOS[block->successors[k].kind].kind_name);
        }
        fprintf(out, "]\n    }%s\n", b + 1 < cfg->block_count + 2 ? "," : "");
    }
    fprintf(out, "  ]\n}\n");
}

static void svg_escape(const char *text, FILE *out) {
    for (const char *p = text; *p; p++) {
        switch (*p) {
        case '&': fputs("&amp;", out); break;
        case '<': fputs("&lt;", out); break;
        case '>': fputs("&gt;", out); break;
        case '"': fputs("&quot;", out); break;
        default: fputc(*p, out); break;
        }
    }
}

void cfg_print_svg(const Cfg *cfg, FILE *out) {
    size_t total = cfg->block_count + 2;
    size_t *depth = calloc(total, sizeof(size_t));
    size_t *column_y = calloc(total + 2, sizeof(size_t));
    if (!depth || !column_y) {
        free(depth);
        free(column_y);
        return;
    }

    /* BFS 分层布局：列 = 距 ENTRY 的层数，行按列内顺序堆叠 */
    bool *dom = cfg_compute_dominators(cfg);
    size_t max_depth = 0;
    for (size_t i = 0; i < total; i++)
        depth[i] = SIZE_MAX;
    {
        size_t *queue = malloc(total * sizeof(size_t));
        size_t head = 0, tail = 0;
        queue[tail++] = cfg->entry_node;
        depth[cfg->entry_node] = 0;
        while (head < tail) {
            size_t node = queue[head++];
            const CfgBlock *block = &cfg->blocks[node];
            for (size_t i = 0; i < block->successor_count; i++) {
                size_t next = block->successors[i].node;
                if (depth[next] == SIZE_MAX) {
                    depth[next] = depth[node] + 1;
                    if (depth[next] > max_depth && !cfg->blocks[next].is_exit)
                        max_depth = depth[next];
                    queue[tail++] = next;
                }
            }
        }
        free(queue);
    }
    for (size_t i = 0; i < total; i++) {
        if (depth[i] == SIZE_MAX)
            depth[i] = 0; /* 不可达块放在第一列 */
        if (cfg->blocks[i].is_exit)
            depth[i] = max_depth + 1;
    }

    const double BOX_W = 280.0;
    const double BOX_H_UNIT = 16.0;
    const double GAP_X = 120.0;
    const double GAP_Y = 30.0;
    const double MARGIN = 30.0;

    double *box_x = malloc(total * sizeof(double));
    double *box_y = malloc(total * sizeof(double));
    double *box_h = malloc(total * sizeof(double));
    double canvas_w = 0, canvas_h = 0;
    for (size_t i = 0; i < total; i++) {
        const CfgBlock *block = &cfg->blocks[i];
        size_t lines = block->instruction_count + 1;
        box_h[i] = 22.0 + lines * BOX_H_UNIT;
        box_x[i] = MARGIN + depth[i] * (BOX_W + GAP_X);
        box_y[i] = MARGIN + column_y[depth[i]];
        column_y[depth[i]] += (size_t)(box_h[i] + GAP_Y);
        if (box_x[i] + BOX_W + MARGIN > canvas_w)
            canvas_w = box_x[i] + BOX_W + MARGIN;
        if (box_y[i] + box_h[i] + MARGIN > canvas_h)
            canvas_h = box_y[i] + box_h[i] + MARGIN;
    }

    fprintf(out, "<svg xmlns=\"http://www.w3.org/2000/svg\" "
                 "width=\"%.0f\" height=\"%.0f\" viewBox=\"0 0 %.0f %.0f\">\n",
            canvas_w, canvas_h, canvas_w, canvas_h);
    fprintf(out, "<defs><marker id=\"arrow\" markerWidth=\"8\" markerHeight=\"8\" "
                 "refX=\"7\" refY=\"4\" orient=\"auto\">"
                 "<path d=\"M0,0 L8,4 L0,8 z\" fill=\"context-stroke\"/></marker>"
                 "</defs>\n");
    fprintf(out, "<rect width=\"100%%\" height=\"100%%\" fill=\"white\"/>\n");

    /* 边（先画线再画框，避免覆盖） */
    for (size_t i = 0; i < total; i++) {
        const CfgBlock *block = &cfg->blocks[i];
        for (size_t k = 0; k < block->successor_count; k++) {
            size_t to = block->successors[k].node;
            CfgEdgeKind kind = block->successors[k].kind;
            bool back = dom && dom[i * total + to];
            double x1 = box_x[i] + BOX_W;
            double y1 = box_y[i] + box_h[i] / 2.0;
            double x2 = box_x[to];
            double y2 = box_y[to] + box_h[to] / 2.0;
            if (kind == CFG_EDGE_FALLTHROUGH && to == i + 1) {
                /* 同列顺序边简化 */
            }
            const char *color = back ? "#d62728" : "#555555";
            const char *dash = kind == CFG_EDGE_FALSE ? " stroke-dasharray=\"5,4\"" : "";
            fprintf(out, "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" "
                         "stroke=\"%s\" stroke-width=\"1.5\"%s marker-end=\"url(#arrow)\"/>\n",
                    x1, y1, x2, y2, color, dash);
            const char *label = CFG_EDGE_INFOS[kind].kind_name;
            if (kind == CFG_EDGE_TRUE || kind == CFG_EDGE_FALSE) {
                fprintf(out, "<text x=\"%.1f\" y=\"%.1f\" font-size=\"11\" "
                             "fill=\"#888888\" font-family=\"monospace\">%s</text>\n",
                        (x1 + x2) / 2.0, (y1 + y2) / 2.0 - 4.0, label);
            }
        }
    }

    /* 块 */
    for (size_t i = 0; i < total; i++) {
        const CfgBlock *block = &cfg->blocks[i];
        char name[16];
        cfg_node_name(cfg, i, name, sizeof(name));
        const char *fill = block->is_entry || block->is_exit ? "#fff3cd" : "#e8f0fe";
        fprintf(out, "<rect x=\"%.1f\" y=\"%.1f\" width=\"%.1f\" height=\"%.1f\" "
                     "rx=\"6\" fill=\"%s\" stroke=\"#333333\" stroke-width=\"1.2\"/>\n",
                box_x[i], box_y[i], BOX_W, box_h[i], fill);
        fprintf(out, "<text x=\"%.1f\" y=\"%.1f\" font-size=\"13\" font-weight=\"bold\" "
                     "font-family=\"monospace\" fill=\"#111111\">",
                box_x[i] + 10.0, box_y[i] + 16.0);
        svg_escape(name, out);
        fprintf(out, "</text>\n");
        for (size_t k = 0; k < block->instruction_count; k++) {
            char buf[96];
            tac_instruction_to_string(
                &cfg->tac->instructions[block->instruction_indices[k]], buf, sizeof(buf));
            fprintf(out, "<text x=\"%.1f\" y=\"%.1f\" font-size=\"12\" "
                         "font-family=\"monospace\" fill=\"#222222\">",
                    box_x[i] + 10.0, box_y[i] + 34.0 + k * BOX_H_UNIT);
            svg_escape(buf, out);
            fprintf(out, "</text>\n");
        }
    }

    fprintf(out, "</svg>\n");
    free(depth);
    free(column_y);
    free(dom);
    free(box_x);
    free(box_y);
    free(box_h);
}
