#ifndef MINIC_CFG_H
#define MINIC_CFG_H

/*
 * 控制流图（docs/TAC与优化规格说明书.md 第 6 章）。
 *
 * CFG 不复制指令内容，只保存指令索引和基本块关系。
 * 另设虚拟 ENTRY 与 EXIT 节点，便于展示和数据流分析：
 * 节点编号 0..block_count-1 为普通基本块 B0..Bn，
 * block_count 为 ENTRY，block_count+1 为 EXIT。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "minic/tac.h"

typedef enum {
    CFG_EDGE_FALLTHROUGH = 0, /* 顺序后继 */
    CFG_EDGE_JUMP,            /* 无条件跳转 */
    CFG_EDGE_TRUE,            /* Cjmp 真分支 */
    CFG_EDGE_FALSE            /* Cjmp 假分支 */
} CfgEdgeKind;

typedef struct {
    const char *kind_name; /* "fallthrough"/"jump"/"true"/"false" */
    CfgEdgeKind kind;
} CfgEdgeInfo;

extern const CfgEdgeInfo CFG_EDGE_INFOS[4];

typedef struct {
    uint32_t node;       /* 目标节点编号（可能是 ENTRY/EXIT 虚拟节点） */
    CfgEdgeKind kind;
} CfgEdge;

typedef struct {
    uint32_t block_id;               /* 基本块编号，文本名 B<block_id> */
    uint32_t *instruction_indices;   /* 指向 tac 指令数组的下标，按原顺序 */
    size_t instruction_count;
    CfgEdge *successors;
    size_t successor_count;
    CfgEdge *predecessors;
    size_t predecessor_count;
    bool is_entry;                   /* 虚拟入口节点 */
    bool is_exit;                    /* 虚拟出口节点 */
} CfgBlock;

typedef struct Cfg {
    const TacProgram *tac;      /* 不拥有 */
    CfgBlock *blocks;           /* block_count + 2 项，末两项为 ENTRY/EXIT */
    size_t block_count;
    size_t entry_node;          /* == block_count */
    size_t exit_node;           /* == block_count + 1 */
} Cfg;

/* 基本块起点规则：第一条指令；跳转目标处的 Label；紧跟 Jmp/Cjmp 的指令。 */
bool cfg_build(const TacProgram *tac, Cfg **out_cfg, DiagnosticList *diagnostics);

void cfg_destroy(Cfg *cfg);

/* 返回定义该标号的基本块节点编号；未定义返回 SIZE_MAX。 */
size_t cfg_label_block(const Cfg *cfg, uint32_t label_index);

/* 不可达节点集合（从 ENTRY 不可达），返回 block_count+2 大小的 bool 数组，
 * 调用方 free。虚拟节点恒为可达。 */
bool *cfg_unreachable_nodes(const Cfg *cfg);

/* 边是否为循环回边（目标支配...此处用简单判定：目标节点在 BFS 序中先于源）。 */
bool cfg_is_back_edge(const Cfg *cfg, size_t from_node, size_t to_node);

/* 序列化：.cfg.json 文本（UTF-8、snake_case、稳定数组顺序）。 */
void cfg_print_json(const Cfg *cfg, FILE *out);

/* 序列化：.cfg.svg（不依赖 Graphviz；回边单独着色，真/假边带标注）。 */
void cfg_print_svg(const Cfg *cfg, FILE *out);

#endif /* MINIC_CFG_H */
