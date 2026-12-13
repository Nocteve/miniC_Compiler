#include "minic/ast.h"
#include "minic/cfg.h"
#include "minic/codegen.h"
#include "minic/common.h"
#include "minic/diagnostic.h"
#include "minic/optimize.h"
#include "minic/output.h"
#include "minic/semantic.h"
#include "minic/tac.h"
#include "minic/token.h"
#include "minic/visualize.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    MODE_LEX = 0,
    MODE_PARSE,
    MODE_CHECK,
    MODE_IR,
    MODE_COMPILE
} RunMode;

static void usage(FILE *stream) {
    fputs("用法: minicc <lex|parse|check|ir|compile> <source.mc> --out-dir <directory> [--no-opt]\n", stream);
}

static char *read_file(const char *path, size_t *length, char *error, size_t error_size) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        snprintf(error, error_size, "无法读取 %s: %s", path, strerror(errno));
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        snprintf(error, error_size, "无法定位文件末尾: %s", path);
        return NULL;
    }
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        snprintf(error, error_size, "无法确定文件大小: %s", path);
        return NULL;
    }
    char *data = malloc((size_t)size + 1);
    if (!data) {
        fclose(file);
        snprintf(error, error_size, "无法分配源文件内存");
        return NULL;
    }
    if (fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        fclose(file);
        snprintf(error, error_size, "读取源文件失败: %s", path);
        return NULL;
    }
    fclose(file);
    if (memchr(data, '\0', (size_t)size)) {
        free(data);
        snprintf(error, error_size, "源文件包含 NUL 字符: %s", path);
        return NULL;
    }
    data[size] = '\0';
    *length = (size_t)size;
    return data;
}

static void path_for(char *buffer, size_t size, const char *directory, const char *name) {
    snprintf(buffer, size, "%s/%s", directory, name);
}

static void print_diagnostics(const DiagnosticList *diagnostics) {
    for (size_t i = 0; i < diagnostics->length; ++i) {
        const Diagnostic *item = &diagnostics->data[i];
        fprintf(stderr, "[%s] %u:%u: %s\n",
                diag_stage_name(item->stage), item->span.line, item->span.column, item->message);
    }
}

static FILE *open_output(const char *path, char *error, size_t error_size) {
    FILE *file = fopen(path, "wb");
    if (!file) snprintf(error, error_size, "无法写入 %s: %s", path, strerror(errno));
    return file;
}

static bool close_output(FILE *file, const char *path, char *error, size_t error_size) {
    if (ferror(file) || fclose(file) != 0) {
        snprintf(error, error_size, "写入文件失败: %s", path);
        return false;
    }
    return true;
}

static bool write_tac(const TacProgram *program, const char *path, char *error, size_t error_size) {
    FILE *file = open_output(path, error, error_size);
    if (!file) return false;
    tac_print(program, file);
    return close_output(file, path, error, error_size);
}

static bool write_cfg(const Cfg *cfg, const char *json_path, const char *svg_path,
                      char *error, size_t error_size) {
    FILE *json = open_output(json_path, error, error_size);
    if (!json) return false;
    cfg_print_json(cfg, json);
    if (!close_output(json, json_path, error, error_size)) return false;

    FILE *svg = open_output(svg_path, error, error_size);
    if (!svg) return false;
    cfg_print_svg(cfg, svg);
    return close_output(svg, svg_path, error, error_size);
}

static bool write_optimization(const OptimizationReport *report, const char *path,
                               char *error, size_t error_size) {
    FILE *file = open_output(path, error, error_size);
    if (!file) return false;
    optimization_report_print_json(report, file);
    return close_output(file, path, error, error_size);
}

static int run_compiler(RunMode mode, const char *input, const char *directory, bool no_opt) {
    char error[512] = {0};
    char path[1024];
    char second_path[1024];
    if (!output_make_directories(directory, error, sizeof(error))) {
        fprintf(stderr, "[io] %s\n", error);
        return 2;
    }

    size_t source_length = 0;
    char *source = read_file(input, &source_length, error, sizeof(error));
    if (!source) {
        fprintf(stderr, "[io] %s\n", error);
        return 2;
    }
    (void)source_length;

    Compilation *compilation = compilation_create(input, source);
    free(source);
    if (!compilation) {
        fputs("[internal] 无法创建编译会话\n", stderr);
        return 2;
    }

    DiagnosticList diagnostics;
    diag_list_init(&diagnostics, compilation);
    TokenStream tokens;
    token_stream_init(&tokens);
    AstProgram *program = NULL;
    SemanticInfo *semantic = NULL;
    SymbolTable *symbols = NULL;
    TacProgram *tac = NULL;
    TacProgram *optimized = NULL;
    Cfg *cfg = NULL;
    Cfg *optimized_cfg = NULL;
    OptimizationReport *report = NULL;
    TargetProgram *target = NULL;
    int exit_code = 0;

    bool lex_ok = lexer_scan(compilation_source(compilation), &tokens, &diagnostics);
    path_for(path, sizeof(path), directory, "tokens.json");
    if (!output_write_tokens(&tokens, input, path, compilation, error, sizeof(error))) {
        fprintf(stderr, "[io] %s\n", error);
        exit_code = 2;
    }
    if (exit_code == 0 && !lex_ok) exit_code = 1;

    if (exit_code == 0 && mode >= MODE_PARSE && !parser_parse(&tokens, &program, &diagnostics)) {
        exit_code = 1;
    }
    if (exit_code == 0 && mode >= MODE_PARSE) {
        path_for(path, sizeof(path), directory, "ast.json");
        if (!output_write_ast(program, NULL, path, compilation, error, sizeof(error))) {
            fprintf(stderr, "[io] %s\n", error);
            exit_code = 2;
        }
        path_for(path, sizeof(path), directory, "ast.svg");
        if (exit_code == 0 && !visualize_ast_svg(program, path, error, sizeof(error))) {
            fprintf(stderr, "[io] %s\n", error);
            exit_code = 2;
        }
    }

    if (exit_code == 0 && mode >= MODE_CHECK) {
        bool sem_ok = semantic_analyze_with_symbols(program, &semantic, &symbols, &diagnostics);
        if (symbols) {
            path_for(path, sizeof(path), directory, "symbols.json");
            if (!output_write_symbols(symbols, path, compilation, error, sizeof(error))) {
                fprintf(stderr, "[io] %s\n", error);
                exit_code = 2;
            }
        }
        if (exit_code == 0 && !sem_ok) {
            exit_code = 1;
        }
    }
    if (exit_code == 0 && mode >= MODE_CHECK) {
        path_for(path, sizeof(path), directory, "checked_ast.json");
        if (!output_write_ast(program, semantic, path, compilation, error, sizeof(error))) {
            fprintf(stderr, "[io] %s\n", error);
            exit_code = 2;
        }
    }

    if (exit_code == 0 && mode >= MODE_IR) {
        if (!tac_generate(program, semantic, &tac, &diagnostics) || !tac_validate(tac, &diagnostics)) {
            exit_code = 2;
        }
    }
    if (exit_code == 0 && mode >= MODE_IR) {
        path_for(path, sizeof(path), directory, "program.tac");
        if (!write_tac(tac, path, error, sizeof(error))) {
            fprintf(stderr, "[io] %s\n", error);
            exit_code = 2;
        }
        if (exit_code == 0 && !cfg_build(tac, &cfg, &diagnostics)) exit_code = 2;
        if (exit_code == 0) {
            path_for(path, sizeof(path), directory, "program.cfg.json");
            path_for(second_path, sizeof(second_path), directory, "program.cfg.svg");
            if (!write_cfg(cfg, path, second_path, error, sizeof(error))) {
                fprintf(stderr, "[io] %s\n", error);
                exit_code = 2;
            }
        }
    }

    if (exit_code == 0 && mode >= MODE_IR && !tac_optimize(tac, &optimized, &report, &diagnostics)) {
        exit_code = 2;
    }
    if (exit_code == 0 && mode >= MODE_IR) {
        path_for(path, sizeof(path), directory, "program.opt.tac");
        if (!write_tac(optimized, path, error, sizeof(error))) {
            fprintf(stderr, "[io] %s\n", error);
            exit_code = 2;
        }
        if (exit_code == 0 && !cfg_build(optimized, &optimized_cfg, &diagnostics)) exit_code = 2;
        if (exit_code == 0) {
            path_for(path, sizeof(path), directory, "program.opt.cfg.json");
            path_for(second_path, sizeof(second_path), directory, "program.opt.cfg.svg");
            if (!write_cfg(optimized_cfg, path, second_path, error, sizeof(error))) {
                fprintf(stderr, "[io] %s\n", error);
                exit_code = 2;
            }
        }
        path_for(path, sizeof(path), directory, "program.opt.json");
        if (exit_code == 0 && !write_optimization(report, path, error, sizeof(error))) {
            fprintf(stderr, "[io] %s\n", error);
            exit_code = 2;
        }
    }

    if (exit_code == 0 && mode == MODE_COMPILE) {
        const TacProgram *selected = no_opt ? tac : optimized;
        if (!codegen_generate_reg(selected, semantic, &target, &diagnostics)) {
            exit_code = 2;
        } else {
            char base[1024];
            snprintf(base, sizeof(base), "%s/program", directory);
            if (!target_write_files(target, base)) {
                fprintf(stderr, "[io] 无法写出目标代码或映射文件\n");
                exit_code = 2;
            }
        }
    }

    if (diag_count(&diagnostics) > 0) {
        print_diagnostics(&diagnostics);
        path_for(path, sizeof(path), directory, "errors.json");
        if (!output_write_errors(&diagnostics, path, compilation, error, sizeof(error))) {
            fprintf(stderr, "[io] %s\n", error);
            exit_code = 2;
        }
    }

    if (target) {
        target_program_destroy(target);
        free(target);
    }
    free(report);
    if (optimized_cfg) cfg_destroy(optimized_cfg);
    if (cfg) cfg_destroy(cfg);
    if (optimized) {
        tac_program_destroy(optimized);
        free(optimized);
    }
    if (tac) {
        tac_program_destroy(tac);
        free(tac);
    }
    if (program) ast_free_program(program);
    token_stream_free(&tokens);
    compilation_destroy(compilation);
    return exit_code;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        usage(stderr);
        return 2;
    }

    RunMode mode;
    if (strcmp(argv[1], "lex") == 0) {
        mode = MODE_LEX;
    } else if (strcmp(argv[1], "parse") == 0) {
        mode = MODE_PARSE;
    } else if (strcmp(argv[1], "check") == 0) {
        mode = MODE_CHECK;
    } else if (strcmp(argv[1], "ir") == 0) {
        mode = MODE_IR;
    } else if (strcmp(argv[1], "compile") == 0) {
        mode = MODE_COMPILE;
    } else {
        usage(stderr);
        return 2;
    }

    const char *input = argv[2];
    const char *directory = NULL;
    bool no_opt = false;
    for (int i = 3; i < argc; ++i) {
        if (strcmp(argv[i], "--out-dir") == 0 && i + 1 < argc) {
            directory = argv[++i];
        } else if (strcmp(argv[i], "--no-opt") == 0) {
            no_opt = true;
        } else {
            fprintf(stderr, "无法识别的参数: %s\n", argv[i]);
            return 2;
        }
    }
    if (!directory) {
        usage(stderr);
        return 2;
    }
    return run_compiler(mode, input, directory, no_opt);
}
