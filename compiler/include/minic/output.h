#ifndef MINIC_OUTPUT_H
#define MINIC_OUTPUT_H

#include <stdbool.h>
#include <stddef.h>

#include "minic/ast.h"
#include "minic/diagnostic.h"
#include "minic/semantic.h"
#include "minic/token.h"

bool output_make_directories(const char *path, char *error, size_t error_size);
bool output_write_text(const char *path,
                       const char *data,
                       size_t length,
                       char *error,
                       size_t error_size);
bool output_write_tokens(const TokenStream *tokens,
                         const char *source_name,
                         const char *path,
                         Compilation *compilation,
                         char *error,
                         size_t error_size);
bool output_write_ast(const AstProgram *program,
                      const SemanticInfo *semantic,
                      const char *path,
                      Compilation *compilation,
                      char *error,
                      size_t error_size);
bool output_write_symbols(const SymbolTable *symbols,
                          const char *path,
                          Compilation *compilation,
                          char *error,
                          size_t error_size);
bool output_write_errors(const DiagnosticList *diagnostics,
                         const char *path,
                         Compilation *compilation,
                         char *error,
                         size_t error_size);

#endif
