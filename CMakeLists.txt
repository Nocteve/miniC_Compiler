cmake_minimum_required(VERSION 3.20)
project(minic_compiler VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

if(MSVC)
    add_compile_options(/utf-8)
endif()

add_library(minic_core
    compiler/src/common.c
    compiler/src/diagnostic.c
    compiler/src/json.c
    compiler/src/lexer.c
    compiler/src/parser.c
    compiler/src/ast.c
    compiler/src/symbol.c
    compiler/src/semantic.c
    compiler/src/tac.c
    compiler/src/cfg.c
    compiler/src/optimize.c
    compiler/src/codegen_reg.c
    compiler/src/visualize.c
    compiler/src/output.c
)
target_include_directories(minic_core PUBLIC compiler/include)

if(MSVC)
    target_compile_options(minic_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(minic_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(minicc compiler/src/main.c)
target_link_libraries(minicc PRIVATE minic_core)

find_program(CARGO_EXECUTABLE cargo REQUIRED)
set(CARGO_TARGET_DIR "${CMAKE_BINARY_DIR}/cargo")
add_custom_target(rust_binaries ALL
    COMMAND "${CARGO_EXECUTABLE}" build --manifest-path "${CMAKE_SOURCE_DIR}/vm/Cargo.toml" --target-dir "${CARGO_TARGET_DIR}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CARGO_TARGET_DIR}/debug/minivm${CMAKE_EXECUTABLE_SUFFIX}"
        "$<TARGET_FILE_DIR:minicc>/minivm${CMAKE_EXECUTABLE_SUFFIX}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CARGO_TARGET_DIR}/debug/minic${CMAKE_EXECUTABLE_SUFFIX}"
        "$<TARGET_FILE_DIR:minicc>/minic${CMAKE_EXECUTABLE_SUFFIX}"
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/vm"
    COMMENT "Building Rust virtual machine and driver"
)

enable_testing()
if(EXISTS "${CMAKE_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
