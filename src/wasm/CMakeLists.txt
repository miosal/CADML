# WebAssembly module (Emscripten only). The size/exception flags and the
# dependency fetch are set by the root CMakeLists before this is added, so
# the fetched deps inherit them. The three libraries hold no platform code,
# so the module is made of all their sources.
file(GLOB CADML_WASM_SRC CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/src/cadml/src/*.cpp
    ${CMAKE_SOURCE_DIR}/src/cadml_compile/src/*.cpp
    ${CMAKE_SOURCE_DIR}/src/engine/src/*.cpp)

add_executable(cadml_wasm cadml_wasm.cpp ${CADML_WASM_SRC})

# Keep the path of the checkout out of the module, so that it does not
# depend on where it was built.
target_compile_options(cadml_wasm PRIVATE
    -ffile-prefix-map=${CMAKE_SOURCE_DIR}=.)

target_include_directories(cadml_wasm PRIVATE
    ${CMAKE_SOURCE_DIR}/src/cadml/include
    ${CMAKE_SOURCE_DIR}/src/cadml_compile/include
    ${CMAKE_SOURCE_DIR}/src/engine/include
    ${CMAKE_SOURCE_DIR}/src/cadml_compile/src   # source_provider.hpp etc.
    ${CMAKE_SOURCE_DIR}/src/engine/src)         # private flat_* headers

target_link_libraries(cadml_wasm PRIVATE
    manifold::manifold
    Clipper2::Clipper2
    pugixml::pugixml
    miniz::miniz
    Lua::Lua
    rapidjson
    picosha2)

target_link_options(cadml_wasm PRIVATE
    --bind
    -sMODULARIZE=1
    -sEXPORT_NAME=createCadml
    -sENVIRONMENT=web,worker,node
    -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=4MB        # default 64 KB is too small for deep import chains
    -sFILESYSTEM=0          # pipeline is pure in-memory
    -sEXPORTED_RUNTIME_METHODS=['ccall'])

# Emit cadml.js (+ cadml.wasm) at the build-dir root (build/wasm/), not the
# subdir default — keeps the node test + CI paths stable.
set_target_properties(cadml_wasm PROPERTIES
    OUTPUT_NAME "cadml"
    SUFFIX ".js"
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
