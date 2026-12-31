# Native command-line tools. Built only for the native target.

# What every tool shares: arguments, loading, diagnostics, exit codes.
add_library(cadml_cli STATIC cli_common.cpp cli_check.cpp)
target_link_libraries(cadml_cli PUBLIC cadml_engine cadml_compile)
target_compile_features(cadml_cli PUBLIC cxx_std_20)
cadml_strict_warnings(cadml_cli)

set(CADML_PIPELINE_TOOLS
    cadmlc:cadml_compile_main.cpp
    cadmlstl:cadml_to_stl_main.cpp
    cadml3mf:cadml_to_3mf_main.cpp
    cadmlcheck:cadml_check_main.cpp
    cadmlbuild:cadml_build_main.cpp
    cadmlmass:cadml_mass_main.cpp
    cadmlbounds:cadml_bounds_main.cpp
    cadmltopo:cadml_topo_main.cpp
    cadmldiff:cadml_diff_main.cpp
    cadmlmeasure:cadml_measure_main.cpp
    cadmlholes:cadml_holes_main.cpp
    cadmlwalls:cadml_walls_main.cpp
    cadmlsection:cadml_section_main.cpp
)
foreach(entry IN LISTS CADML_PIPELINE_TOOLS)
    string(REPLACE ":" ";" parts "${entry}")
    list(GET parts 0 tool_name)
    list(GET parts 1 tool_src)
    add_executable(${tool_name} ${tool_src})
    target_link_libraries(${tool_name} PRIVATE cadml_cli)
endforeach()

# Language server: compiler and engine diagnostics over stdio (rapidjson
# for the JSON).
add_executable(cadmllsp cadml_lsp_main.cpp)
target_link_libraries(cadmllsp PRIVATE cadml_cli rapidjson)
# serverInfo.version reports the software version; project(VERSION …) in
# the top-level CMakeLists.txt is its single source of truth.
target_compile_definitions(cadmllsp PRIVATE
    CADML_SOFTWARE_VERSION="${cadml_VERSION}")

set(CADML_ALL_TOOLS
    cadmlc cadmlstl cadml3mf cadmlcheck cadmlbuild
    cadmlmass cadmlbounds cadmltopo cadmldiff cadmlmeasure
    cadmlholes cadmlwalls cadmlsection cadmllsp)
foreach(tool IN LISTS CADML_ALL_TOOLS)
    target_compile_features(${tool} PRIVATE cxx_std_20)
    cadml_strict_warnings(${tool})
endforeach()

if (CADML_BUILD_TESTS)
    # Runs the tools themselves, so it needs them built first.
    add_executable(cadml_cli_tests tests/test_cli.cpp)
    target_link_libraries(cadml_cli_tests PRIVATE GTest::gtest GTest::gtest_main)
    target_compile_features(cadml_cli_tests PRIVATE cxx_std_20)
    target_compile_definitions(cadml_cli_tests PRIVATE
        CADML_TOOL_DIR="$<TARGET_FILE_DIR:cadmlcheck>")
    add_dependencies(cadml_cli_tests ${CADML_ALL_TOOLS})
    add_test(NAME cadml_cli_tests COMMAND cadml_cli_tests)
endif()
