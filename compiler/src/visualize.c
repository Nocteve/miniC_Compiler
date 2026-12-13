#include "minic/visualize.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NODE_WIDTH 180.0
#define NODE_HEIGHT 58.0
#define NODE_GAP 22.0
#define LEVEL_HEIGHT 105.0
#define SVG_MARGIN 30.0

typedef struct {
    double width;
    double x;
} AstLayout;

static size_t ast_child_count(const AstNode *node) {
    if (!node) {
        return 0;
    }
    switch (node->kind) {
        case AST_PROGRAM:
        case AST_EMPTY:
        case AST_INT_LITERAL:
        case AST_BOOL_LITERAL:
        case AST_IDENTIFIER:
            return node->kind == AST_PROGRAM ? 1 : 0;
        case AST_BLOCK:
            return ((const AstBlock *)node)->count;
        case AST_DECLARATION:
            return ((const AstDeclaration *)node)->init ? 1 : 0;
        case AST_IF:
            return ((const AstIf *)node)->else_branch ? 3 : 2;
        case AST_WHILE:
            return 2;
        case AST_ASSIGN:
        case AST_UNARY:
        case AST_LOAD:
        case AST_WRITE_BYTE:
        case AST_PRINT_INT:
        case AST_PRINT_BOOL:
            return 1;
        case AST_BINARY:
        case AST_STORE:
            return 2;
        default:
            return 0;
    }
}

static const AstNode *ast_child_at(const AstNode *node, size_t index) {
    switch (node->kind) {
        case AST_PROGRAM:
            return (const AstNode *)((const AstProgram *)node)->body;
        case AST_BLOCK:
            return ((const AstBlock *)node)->items[index];
        case AST_DECLARATION:
            return ((const AstDeclaration *)node)->init;
        case AST_IF: {
            const AstIf *value = (const AstIf *)node;
            if (index == 0) return value->cond;
            if (index == 1) return value->then_branch;
            return value->else_branch;
        }
        case AST_WHILE:
            return index == 0 ? ((const AstWhile *)node)->cond
                              : (const AstNode *)((const AstWhile *)node)->body;
        case AST_ASSIGN:
            return ((const AstAssign *)node)->value;
        case AST_UNARY:
            return ((const AstUnary *)node)->operand;
        case AST_BINARY:
            return index == 0 ? ((const AstBinary *)node)->lhs : ((const AstBinary *)node)->rhs;
        case AST_LOAD:
            return ((const AstLoad *)node)->address;
        case AST_WRITE_BYTE:
            return ((const AstWriteByte *)node)->value;
        case AST_STORE:
            return index == 0 ? ((const AstStore *)node)->address
                              : ((const AstStore *)node)->value;
        case AST_PRINT_INT:
            return ((const AstPrintInt *)node)->value;
        case AST_PRINT_BOOL:
            return ((const AstPrintBool *)node)->value;
        default:
            return NULL;
    }
}

static size_t ast_max_id(const AstNode *node) {
    size_t maximum = node ? (size_t)node->id : 0;
    for (size_t i = 0; i < ast_child_count(node); ++i) {
        size_t child = ast_max_id(ast_child_at(node, i));
        if (child > maximum) maximum = child;
    }
    return maximum;
}

static size_t ast_max_depth(const AstNode *node, size_t depth) {
    size_t maximum = depth;
    for (size_t i = 0; i < ast_child_count(node); ++i) {
        size_t child = ast_max_depth(ast_child_at(node, i), depth + 1);
        if (child > maximum) maximum = child;
    }
    return maximum;
}

static double ast_compute_width(const AstNode *node, AstLayout *layouts) {
    double children_width = 0;
    size_t count = ast_child_count(node);
    for (size_t i = 0; i < count; ++i) {
        if (i) children_width += NODE_GAP;
        children_width += ast_compute_width(ast_child_at(node, i), layouts);
    }
    layouts[node->id].width = children_width > NODE_WIDTH ? children_width : NODE_WIDTH;
    return layouts[node->id].width;
}

static void ast_assign_x(const AstNode *node, AstLayout *layouts, double start) {
    size_t count = ast_child_count(node);
    double children_width = 0;
    for (size_t i = 0; i < count; ++i) {
        if (i) children_width += NODE_GAP;
        children_width += layouts[ast_child_at(node, i)->id].width;
    }

    double cursor = start + (layouts[node->id].width - children_width) / 2.0;
    for (size_t i = 0; i < count; ++i) {
        const AstNode *child = ast_child_at(node, i);
        ast_assign_x(child, layouts, cursor);
        cursor += layouts[child->id].width + NODE_GAP;
    }

    if (count == 0) {
        layouts[node->id].x = start + layouts[node->id].width / 2.0;
    } else {
        const AstNode *first = ast_child_at(node, 0);
        const AstNode *last = ast_child_at(node, count - 1);
        layouts[node->id].x = (layouts[first->id].x + layouts[last->id].x) / 2.0;
    }
}

static void svg_text(FILE *file, const char *text) {
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        switch (*p) {
            case '&': fputs("&amp;", file); break;
            case '<': fputs("&lt;", file); break;
            case '>': fputs("&gt;", file); break;
            case '"': fputs("&quot;", file); break;
            case '\'': fputs("&apos;", file); break;
            default: fputc(*p, file); break;
        }
    }
}

static void ast_detail(const AstNode *node, char *buffer, size_t size) {
    buffer[0] = '\0';
    switch (node->kind) {
        case AST_DECLARATION: {
            const AstDeclaration *value = (const AstDeclaration *)node;
            snprintf(buffer, size, "%s %s", ast_type_name(value->type), value->name);
            break;
        }
        case AST_ASSIGN:
            snprintf(buffer, size, "%s =", ((const AstAssign *)node)->name);
            break;
        case AST_INT_LITERAL:
            snprintf(buffer, size, "%d", ((const AstIntLiteral *)node)->value);
            break;
        case AST_BOOL_LITERAL:
            snprintf(buffer, size, "%s", ((const AstBoolLiteral *)node)->value ? "true" : "false");
            break;
        case AST_IDENTIFIER:
            snprintf(buffer, size, "%s", ((const AstIdentifier *)node)->name);
            break;
        case AST_UNARY:
            snprintf(buffer, size, "%s", ast_unary_op_symbol(((const AstUnary *)node)->op));
            break;
        case AST_BINARY:
            snprintf(buffer, size, "%s", ast_binary_op_symbol(((const AstBinary *)node)->op));
            break;
        case AST_READ_BYTE:
            snprintf(buffer, size, "%s", "read_byte()");
            break;
        case AST_LOAD:
            snprintf(buffer, size, "%s", "load");
            break;
        case AST_WRITE_BYTE:
            snprintf(buffer, size, "%s", "write_byte");
            break;
        case AST_STORE:
            snprintf(buffer, size, "%s", "store");
            break;
        case AST_PRINT_INT:
            snprintf(buffer, size, "%s", "printi");
            break;
        case AST_PRINT_BOOL:
            snprintf(buffer, size, "%s", "printb");
            break;
        case AST_BLOCK:
            snprintf(buffer, size, "%zu items", ((const AstBlock *)node)->count);
            break;
        default:
            break;
    }
}

static void ast_draw_edges(FILE *file, const AstNode *node, const AstLayout *layouts, size_t depth) {
    double x1 = layouts[node->id].x;
    double y1 = SVG_MARGIN + depth * LEVEL_HEIGHT + NODE_HEIGHT;
    for (size_t i = 0; i < ast_child_count(node); ++i) {
        const AstNode *child = ast_child_at(node, i);
        double x2 = layouts[child->id].x;
        double y2 = SVG_MARGIN + (depth + 1) * LEVEL_HEIGHT;
        fprintf(file,
                "<path d=\"M %.2f %.2f C %.2f %.2f, %.2f %.2f, %.2f %.2f\" "
                "fill=\"none\" stroke=\"#64748b\" stroke-width=\"1.4\" marker-end=\"url(#arrow)\"/>\n",
                x1, y1, x1, y1 + 24, x2, y2 - 24, x2, y2);
        ast_draw_edges(file, child, layouts, depth + 1);
    }
}

static bool ast_is_expression(const AstNode *node) {
    switch (node->kind) {
        case AST_INT_LITERAL:
        case AST_BOOL_LITERAL:
        case AST_IDENTIFIER:
        case AST_UNARY:
        case AST_BINARY:
        case AST_READ_BYTE:
        case AST_LOAD:
            return true;
        default:
            return false;
    }
}

static void ast_draw_nodes(FILE *file, const AstNode *node, const AstLayout *layouts, size_t depth) {
    double x = layouts[node->id].x - NODE_WIDTH / 2.0;
    double y = SVG_MARGIN + depth * LEVEL_HEIGHT;
    const char *fill = ast_is_expression(node) ? "#eff6ff" : "#f8fafc";
    char detail[256];
    ast_detail(node, detail, sizeof(detail));

    fprintf(file,
            "<rect x=\"%.2f\" y=\"%.2f\" width=\"%.2f\" height=\"%.2f\" rx=\"9\" "
            "fill=\"%s\" stroke=\"#475569\" stroke-width=\"1.2\"/>\n",
            x, y, NODE_WIDTH, NODE_HEIGHT, fill);
    fprintf(file, "<text x=\"%.2f\" y=\"%.2f\" text-anchor=\"middle\" class=\"title\">",
            layouts[node->id].x, y + 22);
    fprintf(file, "#%llu ", (unsigned long long)node->id);
    svg_text(file, ast_kind_name(node->kind));
    fputs("</text>\n", file);
    if (detail[0]) {
        fprintf(file, "<text x=\"%.2f\" y=\"%.2f\" text-anchor=\"middle\" class=\"detail\">",
                layouts[node->id].x, y + 44);
        svg_text(file, detail);
        fputs("</text>\n", file);
    }

    for (size_t i = 0; i < ast_child_count(node); ++i) {
        ast_draw_nodes(file, ast_child_at(node, i), layouts, depth + 1);
    }
}

bool visualize_ast_svg(const AstProgram *program,
                       const char *path,
                       char *error,
                       size_t error_size) {
    if (!program || !path) {
        snprintf(error, error_size, "AST 或输出路径为空");
        return false;
    }

    size_t maximum_id = ast_max_id((const AstNode *)program);
    AstLayout *layouts = calloc(maximum_id + 1, sizeof(*layouts));
    if (!layouts) {
        snprintf(error, error_size, "无法分配 AST 布局内存");
        return false;
    }

    double width = ast_compute_width((const AstNode *)program, layouts) + SVG_MARGIN * 2;
    double height = SVG_MARGIN * 2 + (ast_max_depth((const AstNode *)program, 0) + 1) * LEVEL_HEIGHT;
    ast_assign_x((const AstNode *)program, layouts, SVG_MARGIN);

    FILE *file = fopen(path, "wb");
    if (!file) {
        snprintf(error, error_size, "无法写入 %s: %s", path, strerror(errno));
        free(layouts);
        return false;
    }

    fprintf(file,
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%.0f\" height=\"%.0f\" "
            "viewBox=\"0 0 %.0f %.0f\">\n"
            "<defs><marker id=\"arrow\" markerWidth=\"8\" markerHeight=\"8\" refX=\"7\" "
            "refY=\"4\" orient=\"auto\"><path d=\"M0,0 L8,4 L0,8 z\" fill=\"#64748b\"/></marker></defs>\n"
            "<style>text{font-family:Consolas,'Courier New',monospace;fill:#0f172a}"
            ".title{font-size:13px;font-weight:600}.detail{font-size:12px;fill:#334155}</style>\n",
            width, height, width, height);
    ast_draw_edges(file, (const AstNode *)program, layouts, 0);
    ast_draw_nodes(file, (const AstNode *)program, layouts, 0);
    fputs("</svg>\n", file);

    bool ok = !ferror(file) && fclose(file) == 0;
    if (!ok) snprintf(error, error_size, "写入 SVG 文件失败: %s", path);
    free(layouts);
    return ok;
}
