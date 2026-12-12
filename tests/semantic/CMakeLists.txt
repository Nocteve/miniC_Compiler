# 语义与公共基础设施单元测试（测试方案 2.1 节：轻量入口 + CTest）。
# 由根 CMakeLists.txt 以 add_subdirectory(tests/semantic) 引入。

get_filename_component(MINIC_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

add_executable(semantic_tests
    test_main.c
    test_common.c
    test_diagnostic.c
    test_json.c
    test_symbol.c
    test_semantic.c
    "${MINIC_ROOT}/compiler/src/common.c"
    "${MINIC_ROOT}/compiler/src/diagnostic.c"
    "${MINIC_ROOT}/compiler/src/json.c"
    "${MINIC_ROOT}/compiler/src/symbol.c"
    "${MINIC_ROOT}/compiler/src/semantic.c"
)

target_include_directories(semantic_tests PRIVATE
    "${MINIC_ROOT}/compiler/include"
)

set_target_properties(semantic_tests PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED ON
)

if(MSVC)
    target_compile_options(semantic_tests PRIVATE /W4)
else()
    target_compile_options(semantic_tests PRIVATE -Wall -Wextra)
endif()

add_test(NAME semantic_tests COMMAND semantic_tests)
