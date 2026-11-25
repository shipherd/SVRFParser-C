cmake_minimum_required(VERSION 3.21)
project(svrfparser LANGUAGES C)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
if(MSVC)
    add_compile_options(/W4 /WX)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    add_compile_options(-Wall -Wextra -Wpedantic -Werror
        "$<$<CONFIG:Release,MinSizeRel>:-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=.>"
        "$<$<CONFIG:Release,MinSizeRel>:-ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=build>")
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    # Even optimized COFF objects carry their build paths in CodeView records.
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_BINARY_DIR}" native_build)
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" native_source)
    add_compile_options("$<$<CONFIG:Release,MinSizeRel>:/experimental:deterministic>"
                        "$<$<CONFIG:Release,MinSizeRel>:/pathmap:${native_build}=build>"
                        "$<$<CONFIG:Release,MinSizeRel>:/pathmap:${native_source}=.>")
endif()
add_library(svrfparser STATIC
    src/api.c src/cursor.c src/domain.c src/expression.c src/json.c
    src/lexer.c src/model.c src/parser.c src/printer.c src/include.c src/validation.c
    src/directives.c src/dictionary.c src/manifest.c src/policy.c src/profile.c)
target_include_directories(svrfparser PUBLIC include)
add_executable(svrfparse cli/main.c)
target_link_libraries(svrfparse PRIVATE svrfparser)
include(GNUInstallDirs)
install(TARGETS svrfparser svrfparse
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES include/svrf.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
include(CTest)
if(BUILD_TESTING)
    add_executable(svrftest tests/native.c)
    target_link_libraries(svrftest PRIVATE svrfparser)
    add_test(NAME native COMMAND svrftest)

    set(SVRF_PYTHON_REFERENCE "" CACHE PATH "Optional Python parser checkout for comparison tests")
    if(SVRF_PYTHON_REFERENCE)
        cmake_path(ABSOLUTE_PATH SVRF_PYTHON_REFERENCE BASE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                   NORMALIZE OUTPUT_VARIABLE reference_dir)
        if(NOT EXISTS "${reference_dir}/svrf_parser/__init__.py" OR
           NOT IS_DIRECTORY "${reference_dir}/tests/fixtures")
            message(FATAL_ERROR "SVRF_PYTHON_REFERENCE must contain the Python parser and its public tests.")
        endif()
        find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
    else()
        find_package(Python3 QUIET COMPONENTS Interpreter)
    endif()
    if(Python3_Interpreter_FOUND)
        if(CMAKE_C_COMPILER_ID MATCHES "^(MSVC|GNU)$")
            set(release_check "$<$<CONFIG:Release,MinSizeRel>:--release-library=$<TARGET_FILE:svrfparser>>")
        endif()
        add_test(NAME cli COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/cli.py"
                 $<TARGET_FILE:svrfparse> ${release_check} COMMAND_EXPAND_LISTS)
        if(SVRF_PYTHON_REFERENCE)
            add_test(NAME reference.tables COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_tables.py" "${reference_dir}")
            add_test(NAME reference.parity COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/reference.py" "${reference_dir}"
                $<TARGET_FILE:svrfparse> --extended --roundtrip --validation)
            set_tests_properties(reference.tables reference.parity PROPERTIES LABELS reference)
        endif()
    endif()
endif()
