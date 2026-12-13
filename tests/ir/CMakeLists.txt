# tests/ir：TAC、CFG 与优化的独立单元测试构建。
#
# 用法（在仓库根目录）：
#   cmake -S tests/ir -B build/ir-tests
#   cmake --build build/ir-tests
#   ctest --test-dir build/ir-tests --output-on-failure
#
# 测试直接链接真实编译器模块（compiler/src 下的 common/diagnostic/json/
# ast/symbol/semantic/tac/cfg/optimize），AST 经真实 semantic_analyze
# 标注后交给 tac_generate，与主流水线一致。

cmake_minimum_required(VERSION 3.20)
project(minic_ir_tests C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(MSVC)
    add_compile_options(/W4 /utf-8)
else()
    add_compile_options(-Wall -Wextra)
endif()

enable_testing()

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

add_library(minic_ir STATIC
    ${REPO_ROOT}/compiler/src/common.c
    ${REPO_ROOT}/compiler/src/diagnostic.c
    ${REPO_ROOT}/compiler/src/json.c
    ${REPO_ROOT}/compiler/src/ast.c
    ${REPO_ROOT}/compiler/src/symbol.c
    ${REPO_ROOT}/compiler/src/semantic.c
    ${REPO_ROOT}/compiler/src/tac.c
    ${REPO_ROOT}/compiler/src/cfg.c
    ${REPO_ROOT}/compiler/src/optimize.c
)
target_include_directories(minic_ir PUBLIC ${REPO_ROOT}/compiler/include)

add_library(ir_support STATIC support/src/support.c)
target_include_directories(ir_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/support/include)
target_link_libraries(ir_support PUBLIC minic_ir)

foreach(test_name test_tac_generate test_cfg test_optimize)
    add_executable(${test_name} ${test_name}.c)
    target_link_libraries(${test_name} PRIVATE ir_support)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()
