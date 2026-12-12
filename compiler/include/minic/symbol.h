/*
 * MiniC 符号表与作用域树。
 *
 * 依据《MiniC 语言规格说明书》6.5、6.7 节与《系统架构与模块接口设计》5.4 节：
 * - 每个符号有唯一 symbol_id 与对应的 ir_name（v1、v2 ...）；
 * - 作用域树记录父子关系；变量引用从当前作用域向外逐层查找；
 * - main 最外层语句块中的声明标记 main_outer；
 * - 同作用域重复声明由 symbol_declare 返回结果报告，由调用方生成诊断。
 */
#ifndef MINIC_SYMBOL_H
#define MINIC_SYMBOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "minic/common.h"
#include "minic/json.h"

/* MiniC 只有 int 与 bool 两种值类型（规格 6.1），不做隐式转换。 */
typedef enum {
    MINIC_TYPE_INVALID = 0,
    MINIC_TYPE_INT,
    MINIC_TYPE_BOOL
} MinicType;

/* "int" / "bool"；INVALID 返回 "invalid"。 */
const char *minic_type_name(MinicType type);

typedef uint32_t SymbolId; /* 0 表示无效 */
typedef uint32_t ScopeId;  /* 0 表示无效（根作用域为 1） */

typedef struct {
    SymbolId id;               /* 从 1 开始按声明顺序编号 */
    const char *ir_name;       /* "v<id>"，内存区拥有 */
    const char *name;          /* 源程序中的变量名 */
    MinicType type;
    ScopeId scope_id;          /* 声明所在作用域 */
    bool main_outer;           /* 是否声明于 main 最外层语句块 */
    SourceSpan declaration_span; /* 变量名标识符的位置 */
} Symbol;

typedef struct {
    ScopeId id;
    ScopeId parent;            /* 0 = 无父作用域 */
    SymbolId *locals;          /* 本作用域内声明的符号，按声明顺序 */
    size_t local_count;
    size_t local_capacity;
} Scope;

typedef struct SymbolTable SymbolTable;

/* 创建空符号表（自带根作用域尚未创建，用 symbol_add_scope 创建）。 */
SymbolTable *symbol_table_create(Compilation *compilation);

/* 新建作用域并返回其 id，parent 为 0 表示根作用域。 */
ScopeId symbol_add_scope(SymbolTable *table, Compilation *compilation, ScopeId parent);

/*
 * 在 scope 中声明变量。name 在调用方生命周期内必须有效（通常为内存区字符串）。
 * 同一作用域重复声明返回 SYMBOL_DECLARE_DUPLICATE 且 *out_id 置 0；
 * 成功返回 SYMBOL_DECLARE_OK，*out_id 为新符号 id。
 */
typedef enum {
    SYMBOL_DECLARE_OK = 0,
    SYMBOL_DECLARE_DUPLICATE
} SymbolDeclareResult;

SymbolDeclareResult symbol_declare(SymbolTable *table,
                                   Compilation *compilation,
                                   ScopeId scope,
                                   const char *name,
                                   MinicType type,
                                   SourceSpan declaration_span,
                                   bool main_outer,
                                   SymbolId *out_id);

/* 从 from_scope 向外逐层查找最近可见声明，未找到返回 0。 */
SymbolId symbol_lookup(const SymbolTable *table, ScopeId from_scope, const char *name);

const Symbol *symbol_get(const SymbolTable *table, SymbolId id);
const Scope *scope_get(const SymbolTable *table, ScopeId id);
size_t symbol_count(const SymbolTable *table);
size_t scope_count(const SymbolTable *table);

/* 写出《系统架构与模块接口设计》5.4 节的 symbols.json 内容。 */
bool symbol_table_write_json(const SymbolTable *table, JsonBuffer *buffer);

#endif /* MINIC_SYMBOL_H */
