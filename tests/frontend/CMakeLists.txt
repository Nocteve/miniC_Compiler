# 前端（词法/语法/AST）单元测试独立构建入口。
#
# 用法（不依赖根 CMake，便于前端模块独立开发与回归）：
#   cmake -S tests/frontend -B build/frontend-tests -G "MinGW Makefiles"
#   cmake --build build/frontend-tests
#   ctest --test-dir build/frontend-tests --output-on-failure
#
# 测试直接链接正式的公共基础设施（compiler/src/common.c、diagnostic.c、
# json.c），使用 compiler/include 下的正式头文件，与真实编译流程一致。

cmake_minimum_required(VERSION 3.20)
project(minic_frontend_tests C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

set(COMPILER_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)

add_executable(frontend_tests
    src/test_main.c
    src/test_util.c
    src/test_lexer.c
    src/test_parser.c
    src/test_ast.c
    ${COMPILER_ROOT}/compiler/src/lexer.c
    ${COMPILER_ROOT}/compiler/src/parser.c
    ${COMPILER_ROOT}/compiler/src/ast.c
    ${COMPILER_ROOT}/compiler/src/common.c
    ${COMPILER_ROOT}/compiler/src/diagnostic.c
    ${COMPILER_ROOT}/compiler/src/json.c
)

target_include_directories(frontend_tests PRIVATE
    ${COMPILER_ROOT}/compiler/include
)

enable_testing()
add_test(NAME frontend_tests COMMAND frontend_tests)
