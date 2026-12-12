/*
 * MiniC JSON 输出基础：增量式 JSON 缓冲区。
 *
 * 依据《系统架构与模块接口设计》5.1 节：
 * - UTF-8；字段名 snake_case（由调用方保证）；
 * - JSON 字符串统一转义引号、反斜杠和控制字符；
 * - 数组顺序稳定；
 * - 源位置包含文件、行、列、偏移和长度。
 *
 * 缓冲区由编译内存区拥有，不做单独释放。
 * 逗号由 begin/key/value 系列函数自动维护；调用方负责配对 begin/end。
 */
#ifndef MINIC_JSON_H
#define MINIC_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "minic/common.h"

typedef struct JsonBuffer JsonBuffer;

struct JsonBuffer {
    Compilation *compilation;
    char *data;
    size_t length;
    size_t capacity;
    /* 容器栈：0 = 对象，1 = 数组；first 标记每层第一个元素 */
    uint8_t *container_stack;
    uint8_t *first_stack;
    size_t depth;
    size_t stack_capacity;
    uint8_t after_key; /* 上一个写入的是对象字段名冒号，下一个值不加逗号 */
};

void json_buffer_init(JsonBuffer *buffer, Compilation *compilation);

/* 缓冲区内容与长度。数据 NUL 结尾，可直接作为 C 字符串使用。 */
const char *json_buffer_data(const JsonBuffer *buffer);
size_t json_buffer_length(const JsonBuffer *buffer);

bool json_begin_object(JsonBuffer *buffer);
bool json_end_object(JsonBuffer *buffer);
bool json_begin_array(JsonBuffer *buffer);
bool json_end_array(JsonBuffer *buffer);

/* 写对象字段名（含随后的冒号）。 */
bool json_key(JsonBuffer *buffer, const char *key);

bool json_string_value(JsonBuffer *buffer, const char *value);
bool json_int_value(JsonBuffer *buffer, long long value);
bool json_uint_value(JsonBuffer *buffer, unsigned long long value);
bool json_bool_value(JsonBuffer *buffer, bool value);
bool json_null_value(JsonBuffer *buffer);

/* 直接写入一段已经格式化好的 JSON 文本。 */
bool json_raw_value(JsonBuffer *buffer, const char *raw);

/* 源位置：{"file": ..., "line": n, "column": n, "offset": n, "length": n} */
bool json_span_value(JsonBuffer *buffer, const SourceSpan *span);

#endif /* MINIC_JSON_H */
