cmake_minimum_required(VERSION 4.3)

project(template LANGUAGES CXX)

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(template_BUILD_TESTS "Build tests" ${PROJECT_IS_TOP_LEVEL})
option(template_BUILD_EXAMPLES "Build examples" ${PROJECT_IS_TOP_LEVEL})
option(template_NATIVE "Optimize for the host CPU (-march=native)" ON)
option(template_COVERAGE "Instrument for clang source-based coverage" OFF)
set(template_COVERAGE_MIN 80 CACHE STRING "Minimum line coverage (%) for the coverage target")
option(template_MUTATION "Build mutants with Mull and add the mutation target" OFF)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# No C++ modules here; keeps compile_commands.json usable by clang-tidy/cppcheck without a build.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")

# Shared settings for our own targets (not third-party deps or consumers).
add_library(template_options INTERFACE)
target_compile_options(template_options INTERFACE
    -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow
    $<$<BOOL:${PROJECT_IS_TOP_LEVEL}>:-Werror>
    $<$<CONFIG:Release>:-flto=full>
    $<$<BOOL:${template_NATIVE}>:-march=native>
)
target_link_options(template_options INTERFACE
    $<$<CONFIG:Release>:-flto=full>
)
include(cmake/pgo.cmake)
if(NOT _template_profile_collection)
    target_link_options(template_options INTERFACE $<$<CONFIG:Release>:-s>)
endif()

add_library(template src/lib.cpp)
add_library(template::template ALIAS template)
target_include_directories(template PUBLIC include)
target_link_libraries(template PRIVATE $<BUILD_INTERFACE:template_options>)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND (template_BUILD_EXAMPLES OR template_BUILD_TESTS))
    option(APP_SECCOMP "Install an additional libseccomp filter" OFF)
    add_library(app-security STATIC src/permissions.cpp)
    target_include_directories(app-security PUBLIC src)
    target_link_libraries(app-security PRIVATE template_options)
    if(APP_SECCOMP)
        find_library(SECCOMP_LIBRARY seccomp REQUIRED)
        target_compile_definitions(app-security PUBLIC APP_SECCOMP)
        target_link_libraries(app-security PRIVATE "${SECCOMP_LIBRARY}")
    endif()
    if(template_PGO STREQUAL "GENERATE")
        target_compile_definitions(app-security PRIVATE APP_WRITE_PROFILES)
    endif()
endif()

if(template_BUILD_EXAMPLES)
    add_executable(template_example examples/main.cpp)
    target_link_libraries(template_example PRIVATE template template_options)
    if(TARGET app-security)
        target_link_libraries(template_example PRIVATE app-security)
    endif()
endif()

if(template_BUILD_TESTS)
    enable_testing()
    if(TARGET app-security)
        add_executable(security-test tests/permissions.cpp)
        target_link_libraries(security-test PRIVATE app-security template_options)
        add_test(NAME permissions COMMAND security-test)
    endif()
    include(FetchContent)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.tar.gz
        SYSTEM
        FIND_PACKAGE_ARGS NAMES GTest
    )
    # Property-based testing; no tagged releases, so pinned to a commit.
    set(RC_ENABLE_GTEST ON CACHE BOOL "" FORCE)
    FetchContent_Declare(rapidcheck
        URL https://github.com/emil-e/rapidcheck/archive/6e8dadfdafa3a74eabb52ead87f8787f72eccd0b.tar.gz
        SYSTEM
    )
    FetchContent_MakeAvailable(googletest rapidcheck)

    add_executable(template_tests tests/test_lib.cpp)
    target_link_libraries(template_tests PRIVATE template template_options GTest::gtest_main rapidcheck_gtest)

    include(GoogleTest)
    gtest_discover_tests(template_tests)
endif()

if(template_COVERAGE)
    target_compile_options(template_options INTERFACE -fprofile-instr-generate -fcoverage-mapping)
    target_link_options(template_options INTERFACE -fprofile-instr-generate)

    # Prefer the LLVM tools that ship next to the compiler (e.g. /usr/lib/llvm-22/bin).
    file(REAL_PATH "${CMAKE_CXX_COMPILER}" _cxx_real)
    get_filename_component(_llvm_bin "${_cxx_real}" DIRECTORY)
    find_program(LLVM_PROFDATA llvm-profdata HINTS "${_llvm_bin}" REQUIRED)
    find_program(LLVM_COV llvm-cov HINTS "${_llvm_bin}" REQUIRED)

    set(_cov_dir "${CMAKE_BINARY_DIR}/coverage")
    set(_cov_args $<TARGET_FILE:template_tests> -instr-profile=${_cov_dir}/coverage.profdata
        -ignore-filename-regex=/_deps/ -ignore-filename-regex=/tests/)
    if(TARGET security-test)
        list(APPEND _cov_args -object $<TARGET_FILE:security-test>)
    endif()
    add_custom_target(coverage
        COMMAND ${CMAKE_COMMAND} -E rm -rf ${_cov_dir}
        COMMAND ${CMAKE_COMMAND} -E env LLVM_PROFILE_FILE=${_cov_dir}/%p.profraw
            ${CMAKE_CTEST_COMMAND} --test-dir ${CMAKE_BINARY_DIR} --output-on-failure
        COMMAND ${LLVM_PROFDATA} merge -sparse ${_cov_dir}/*.profraw -o ${_cov_dir}/coverage.profdata
        COMMAND ${LLVM_COV} report ${_cov_args}
        COMMAND ${LLVM_COV} show ${_cov_args} -format=html -output-dir=${_cov_dir}/html
        COMMAND ${CMAKE_COMMAND} -DLLVM_COV=${LLVM_COV} -DMIN=${template_COVERAGE_MIN}
            "-DARGS=$<JOIN:${_cov_args},$<COMMA>>" -P ${PROJECT_SOURCE_DIR}/cmake/check_coverage.cmake
        DEPENDS template_tests
        COMMENT "Coverage report: ${_cov_dir}/html/index.html"
    )
    if(TARGET security-test)
        add_dependencies(coverage security-test)
    endif()
endif()

# Mutation testing with Mull: cmake --workflow --preset mutation
if(template_MUTATION)
    # Mull ships one plugin/runner per LLVM major; pick the one matching the compiler.
    string(REGEX MATCH "^[0-9]+" _llvm_major "${CMAKE_CXX_COMPILER_VERSION}")
    find_file(MULL_PLUGIN mull-ir-frontend-${_llvm_major}
        PATHS /usr/lib /usr/local/lib /opt/homebrew/lib NO_DEFAULT_PATH REQUIRED)
    find_program(MULL_RUNNER mull-runner-${_llvm_major} REQUIRED)

    # Only our targets get mutants; mull.yml excludes tests/.
    target_compile_options(template_options INTERFACE -fpass-plugin=${MULL_PLUGIN} -g -grecord-command-line)
    add_custom_target(mutation
        COMMAND ${MULL_RUNNER} $<TARGET_FILE:template_tests>
        DEPENDS template_tests
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
        USES_TERMINAL
    )
    if(TARGET security-test)
        add_custom_command(TARGET mutation POST_BUILD
            COMMAND ${MULL_RUNNER} $<TARGET_FILE:security-test>
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
            USES_TERMINAL
        )
        add_dependencies(mutation security-test)
    endif()
endif()

# Static analysis on our sources: cmake --workflow --preset lint
if(PROJECT_IS_TOP_LEVEL)
    file(GLOB_RECURSE _lint_sources CONFIGURE_DEPENDS
        ${PROJECT_SOURCE_DIR}/src/*.cpp ${PROJECT_SOURCE_DIR}/examples/*.cpp ${PROJECT_SOURCE_DIR}/tests/*.cpp)

    if(NOT TARGET app-security)
        list(REMOVE_ITEM _lint_sources "${PROJECT_SOURCE_DIR}/src/permissions.cpp")
    endif()
    if(NOT TARGET security-test)
        list(REMOVE_ITEM _lint_sources "${PROJECT_SOURCE_DIR}/tests/permissions.cpp")
    endif()

    find_program(CLANG_TIDY clang-tidy)
    if(CLANG_TIDY)
        add_custom_target(tidy
            COMMAND ${CLANG_TIDY} -p ${CMAKE_BINARY_DIR} --fix --fix-notes --quiet ${_lint_sources}
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
            USES_TERMINAL
        )
    endif()

    find_program(CPPCHECK cppcheck)
    if(CPPCHECK)
        add_custom_target(cppcheck
            COMMAND ${CPPCHECK} --project=${CMAKE_BINARY_DIR}/compile_commands.json -i${CMAKE_BINARY_DIR}
                --enable=warning,style,performance,portability --inline-suppr
                --suppress=missingIncludeSystem --error-exitcode=1 --quiet
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
            USES_TERMINAL
        )
    endif()
endif()
