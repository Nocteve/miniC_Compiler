/*
 * MiniC 公共基础设施：源位置、编译内存区、字符串、动态数组。
 *
 * 依据《系统架构与模块接口设计》3.1、3.3、3.4 节：
 * - 所有阶段统一使用 SourceSpan，行号列号从 1 开始，字节偏移从 0 开始；
 * - 每次编译创建一个 Compilation 对象，编译期对象统一由内存区分配，
 *   编译结束后一次性释放；
 * - 模块入口用 bool 表示结果，具体错误记录在诊断列表中。
 */
#ifndef MINIC_COMMON_H
#define MINIC_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

/* 统一源位置。file 为编译内存区拥有的字符串，可为 NULL。 */
typedef struct {
    const char *file;
    uint32_t line;
    uint32_t column;
    uint32_t offset;
    uint32_t length;
} SourceSpan;

/* 源文件视图，内容指向编译内存区。 */
typedef struct {
    const char *file_name;
    const char *text; /* NUL 结尾 */
    size_t length;
} SourceFile;

/* 编译会话：内存区 + 源文件。实现细节在 common.c。 */
typedef struct Compilation Compilation;

/*
 * 创建编译会话。file_name 与 source_text 的内容被复制进内存区，
 * 调用方可以释放自己的缓冲区。source_text 必须 NUL 结尾。
 */
Compilation *compilation_create(const char *file_name, const char *source_text);
void compilation_destroy(Compilation *compilation);

/* 返回源文件视图，生命周期与 Compilation 相同。 */
const SourceFile *compilation_source(const Compilation *compilation);

/*
 * 从内存区分配 size 字节，按 16 字节对齐并清零。
 * 内存随 compilation_destroy 一次性释放，不能单独 free。
 * 分配失败返回 NULL。
 */
void *compilation_alloc(Compilation *compilation, size_t size);

/* 分配 count 个元素的数组（自动检查溢出并清零），失败返回 NULL。 */
void *compilation_alloc_array(Compilation *compilation, size_t count, size_t element_size);

/* 复制字符串到内存区，失败返回 NULL。 */
char *compilation_strdup(Compilation *compilation, const char *text);
char *compilation_strndup(Compilation *compilation, const char *text, size_t length);

/* 格式化字符串到内存区，失败返回 NULL。 */
char *compilation_vsprintf(Compilation *compilation, const char *format, va_list args);
char *compilation_sprintf(Compilation *compilation, const char *format, ...);

/*
 * 泛型动态数组。
 * 在头文件中用 MINIC_DARRAY_DECL 声明类型与 push 原型，
 * 在一个 .c 文件中用 MINIC_DARRAY_IMPL 生成实现。
 * 数组缓冲区由编译内存区分配，不单独释放。
 */
#define MINIC_DARRAY_DECL(Name, ElemType)                                     \
    typedef struct Name {                                                     \
        ElemType *data;                                                       \
        size_t length;                                                        \
        size_t capacity;                                                      \
    } Name;                                                                   \
    bool Name##_push(Name *array, Compilation *compilation, ElemType element)

#define MINIC_DARRAY_IMPL(Name, ElemType)                                     \
    bool Name##_push(Name *array, Compilation *compilation, ElemType element) \
    {                                                                         \
        if (array->length == array->capacity) {                               \
            size_t new_capacity = array->capacity ? array->capacity * 2 : 8;  \
            ElemType *new_data =                                              \
                compilation_alloc_array(compilation, new_capacity,            \
                                        sizeof(ElemType));                    \
            if (new_data == NULL) {                                           \
                return false;                                                 \
            }                                                                 \
            for (size_t i_ = 0; i_ < array->length; ++i_) {                   \
                new_data[i_] = array->data[i_];                               \
            }                                                                 \
            array->data = new_data;                                           \
            array->capacity = new_capacity;                                   \
        }                                                                     \
        array->data[array->length++] = element;                               \
        return true;                                                          \
    }

#endif /* MINIC_COMMON_H */
