add_subdirectory(frontend)
add_subdirectory(semantic)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ir/CMakeLists.txt")
    add_subdirectory(ir)
endif()

find_program(BASH_EXECUTABLE bash)
if(BASH_EXECUTABLE)
    add_test(NAME backend_tests
        COMMAND "${BASH_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/backend/run_backend_tests.sh"
    )
    set_tests_properties(backend_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )
endif()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME integration_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/integration/run_tests.py"
            --minic "$<TARGET_FILE_DIR:minicc>/minic${CMAKE_EXECUTABLE_SUFFIX}"
            --minicc "$<TARGET_FILE:minicc>"
            --minivm "$<TARGET_FILE_DIR:minicc>/minivm${CMAKE_EXECUTABLE_SUFFIX}"
            --source-root "${CMAKE_SOURCE_DIR}"
            --output-root "${CMAKE_BINARY_DIR}/integration-results"
    )
    set_tests_properties(integration_tests PROPERTIES
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    )

    add_custom_target(check_bootstrap
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/integration/run_bootstrap.py"
            --minicc "$<TARGET_FILE:minicc>"
            --minivm "$<TARGET_FILE_DIR:minicc>/minivm${CMAKE_EXECUTABLE_SUFFIX}"
            --source-root "${CMAKE_SOURCE_DIR}"
            --output-root "${CMAKE_BINARY_DIR}/bootstrap"
        DEPENDS minicc rust_binaries
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Verifying MiniC compiler stages and examples"
    )

    add_custom_target(check_mce
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/integration/run_mce.py"
            --minicc "$<TARGET_FILE:minicc>"
            --minivm "$<TARGET_FILE_DIR:minicc>/minivm${CMAKE_EXECUTABLE_SUFFIX}"
            --source-root "${CMAKE_SOURCE_DIR}"
            --output-root "${CMAKE_BINARY_DIR}/mce"
        DEPENDS minicc rust_binaries
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        COMMENT "Verifying MCE assembly, interactive shell, and batch execution"
    )
endif()
