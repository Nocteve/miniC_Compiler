#include "test_framework.h"
#include "test_util.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* AST 数据结构单元测试：稳定节点编号（前序、确定、跨解析一致）、源位置、   */
/* 类型与符号名称。                                                      */
/* ------------------------------------------------------------------ */

/* 源：int main(){ int abc = 1 + 2; }
 * 前序编号应为：Program=1 Block=2 Decl=3 Binary=4 IntLit(1)=5 IntLit(2)=6 */
static void test_preorder_ids(void) {
    ParseResult r = parse_string("int main(){ int abc = 1 + 2; }");
    AstProgram *prog;
    AstBlock *block;
    AstDeclaration *decl;
    AstBinary *binary;
    CHECK(r.parse_ok);
    prog = r.program;
    CHECK(prog->base.id == 1);
    block = prog->body;
    CHECK(block->base.id == 2);
    CHECK(block->count == 1);
    decl = (AstDeclaration *)block->items[0];
    CHECK(decl->base.id == 3);
    CHECK(decl->base.kind == AST_DECLARATION);
    CHECK(decl->type == AST_TYPE_INT);
    binary = (AstBinary *)decl->init;
    CHECK(binary->base.id == 4);
    CHECK(binary->lhs->id == 5);
    CHECK(binary->rhs->id == 6);
    parse_result_free(&r);
}

/* 同一源码多次解析，节点编号完全一致；不同解析之间无全局状态泄漏 */
static void test_ids_are_stable_across_parses(void) {
    const char *src =
        "int main() {\n"
        "    int a = 1;\n"
        "    while (a < 10) { a = a + 1; }\n"
        "}\n";
    ParseResult r1 = parse_string(src);
    ParseResult r2 = parse_string(src);
    uint64_t ids1[64], ids2[64];
    size_t n1 = 0, n2 = 0;

    /* 前序收集编号 */
    {
        AstWhile *w = (AstWhile *)r1.program->body->items[1];
        ids1[n1++] = r1.program->base.id;
        ids1[n1++] = r1.program->body->base.id;
        ids1[n1++] = r1.program->body->items[0]->id;   /* decl a = 1 */
        ids1[n1++] = ((AstDeclaration *)r1.program->body->items[0])->init->id;
        ids1[n1++] = w->base.id;
        ids1[n1++] = w->cond->id;
        ids1[n1++] = ((AstBinary *)w->cond)->lhs->id;
        ids1[n1++] = ((AstBinary *)w->cond)->rhs->id;
        ids1[n1++] = w->body->id;                       /* inner block */
        ids1[n1++] = ((AstBlock *)w->body)->items[0]->id;
    }
    {
        AstWhile *w = (AstWhile *)r2.program->body->items[1];
        ids2[n2++] = r2.program->base.id;
        ids2[n2++] = r2.program->body->base.id;
        ids2[n2++] = r2.program->body->items[0]->id;
        ids2[n2++] = ((AstDeclaration *)r2.program->body->items[0])->init->id;
        ids2[n2++] = w->base.id;
        ids2[n2++] = w->cond->id;
        ids2[n2++] = ((AstBinary *)w->cond)->lhs->id;
        ids2[n2++] = ((AstBinary *)w->cond)->rhs->id;
        ids2[n2++] = w->body->id;
        ids2[n2++] = ((AstBlock *)w->body)->items[0]->id;
    }
    CHECK(r1.parse_ok && r2.parse_ok);
    CHECK(n1 == n2);
    CHECK(memcmp(ids1, ids2, n1 * sizeof(uint64_t)) == 0);
    /* 根节点编号总是 1，证明没有跨编译的全局计数器 */
    CHECK(ids1[0] == 1);
    parse_result_free(&r1);
    parse_result_free(&r2);
}

static void test_declaration_spans(void) {
    /* 偏移：int main(){ =0..10, ' '=11, int=12..14, ' '=15, abc=16..18,
     *       ' '=19, ==20, ' '=21, 1=22, ' '=23, +=24, ' '=25, 2=26, ;=27 */
    ParseResult r = parse_string("int main(){ int abc = 1 + 2; }");
    AstDeclaration *decl;
    AstBinary *binary;
    CHECK(r.parse_ok);
    decl = (AstDeclaration *)r.program->body->items[0];
    CHECK_SPAN(decl->base.span, 1, 13, 12, 16);   /* int abc = 1 + 2; */
    CHECK_SPAN(decl->name_span, 1, 17, 16, 3);    /* abc */
    CHECK_STREQ(decl->name, "abc");
    binary = (AstBinary *)decl->init;
    CHECK_SPAN(binary->base.span, 1, 23, 22, 5);  /* 1 + 2 */
    parse_result_free(&r);
}

static void test_names_and_symbols(void) {
    CHECK_STREQ(ast_kind_name(AST_PROGRAM), "Program");
    CHECK_STREQ(ast_kind_name(AST_BLOCK), "Block");
    CHECK_STREQ(ast_kind_name(AST_DECLARATION), "Declaration");
    CHECK_STREQ(ast_kind_name(AST_IF), "If");
    CHECK_STREQ(ast_kind_name(AST_WHILE), "While");
    CHECK_STREQ(ast_kind_name(AST_ASSIGN), "Assign");
    CHECK_STREQ(ast_kind_name(AST_EMPTY), "Empty");
    CHECK_STREQ(ast_kind_name(AST_INT_LITERAL), "IntLiteral");
    CHECK_STREQ(ast_kind_name(AST_BOOL_LITERAL), "BoolLiteral");
    CHECK_STREQ(ast_kind_name(AST_IDENTIFIER), "Identifier");
    CHECK_STREQ(ast_kind_name(AST_UNARY), "UnaryExpr");
    CHECK_STREQ(ast_kind_name(AST_BINARY), "BinaryExpr");

    CHECK_STREQ(ast_type_name(AST_TYPE_INT), "int");
    CHECK_STREQ(ast_type_name(AST_TYPE_BOOL), "bool");

    CHECK_STREQ(ast_unary_op_symbol(AST_UNARY_POS), "+");
    CHECK_STREQ(ast_unary_op_symbol(AST_UNARY_NEG), "-");
    CHECK_STREQ(ast_unary_op_symbol(AST_UNARY_NOT), "!");

    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_ADD), "+");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_SUB), "-");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_MUL), "*");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_DIV), "/");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_LT), "<");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_GT), ">");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_LE), "<=");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_GE), ">=");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_EQ), "==");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_NE), "!=");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_AND), "&&");
    CHECK_STREQ(ast_binary_op_symbol(AST_BIN_OR), "||");
}

static void test_bool_literals_and_identifiers(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    bool t = true;\n"
        "    bool f = false;\n"
        "    t = f;\n"
        "}\n");
    AstDeclaration *d1, *d2;
    AstAssign *a1;
    CHECK(r.parse_ok);
    d1 = (AstDeclaration *)r.program->body->items[0];
    d2 = (AstDeclaration *)r.program->body->items[1];
    a1 = (AstAssign *)r.program->body->items[2];
    CHECK(d1->type == AST_TYPE_BOOL);
    CHECK(((AstBoolLiteral *)d1->init)->value == true);
    CHECK(((AstBoolLiteral *)d2->init)->value == false);
    CHECK(a1->value->kind == AST_IDENTIFIER);
    CHECK_STREQ(((AstIdentifier *)a1->value)->name, "f");
    parse_result_free(&r);
}

static void test_builtin_io_nodes_and_names(void) {
    /* 内建节点的前序编号稳定，kind 名称用于 ast.json */
    const char *src =
        "int main()\n"
        "{\n"
        "    int a = read_byte();\n"
        "    store(1, load(a));\n"
        "    printi(a);\n"
        "    printb(a > 0);\n"
        "}\n";
    ParseResult r = parse_string(src);
    AstStore *store;
    AstLoad *load;
    AstProgram *p2;
    uint64_t id_a, id_store;
    CHECK(r.parse_ok);
    CHECK(r.program->base.id == 1);
    /* Program(1) Block(2) decl(3) init ReadByte(4) ; store(5) addr 1(6)
     * value Load(7) addr id a(8) ; printi(9) value a(10) ;
     * printb(11) value >(12) a(13) 0(14) */
    store = (AstStore *)r.program->body->items[1];
    CHECK(store->base.kind == AST_STORE);
    id_store = store->base.id;
    CHECK(id_store == 5);
    load = (AstLoad *)store->value;
    CHECK(load->base.id == 7);
    CHECK_STREQ(ast_kind_name(AST_READ_BYTE), "ReadByte");
    CHECK_STREQ(ast_kind_name(AST_LOAD), "Load");
    CHECK_STREQ(ast_kind_name(AST_WRITE_BYTE), "WriteByte");
    CHECK_STREQ(ast_kind_name(AST_STORE), "Store");
    CHECK_STREQ(ast_kind_name(AST_PRINT_INT), "PrintInt");
    CHECK_STREQ(ast_kind_name(AST_PRINT_BOOL), "PrintBool");
    /* 同一源码再次解析，编号一致 */
    id_a = load->address->id;
    {
        ParseResult again = parse_string(src);
        CHECK(again.parse_ok);
        p2 = again.program;
        CHECK(((AstStore *)p2->body->items[1])->base.id == id_store);
        CHECK(((AstLoad *)((AstStore *)p2->body->items[1])->value)->address->id == id_a);
        parse_result_free(&again);
    }
    parse_result_free(&r);
}

REGISTER_TEST(test_preorder_ids)
REGISTER_TEST(test_ids_are_stable_across_parses)
REGISTER_TEST(test_declaration_spans)
REGISTER_TEST(test_names_and_symbols)
REGISTER_TEST(test_bool_literals_and_identifiers)
REGISTER_TEST(test_builtin_io_nodes_and_names)
