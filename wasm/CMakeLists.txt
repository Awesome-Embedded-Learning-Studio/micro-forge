# The wasm engine artifact, configured with the Emscripten toolchain
# (emcmake). Each guest links its native machine library and loader.
#
# Native configure: cmake -S . -B build          (wasm target not built)
# Wasm configure:   emcmake cmake -S . -B build-wasm
# Build:            cmake --build build-wasm
#
# Usage (plain cmake; MICRO_FORGE_WASM wires the Emscripten toolchain):
#   cmake -S . -B build-wasm -DMICRO_FORGE_WASM=ON
#   cmake --build build-wasm
#
# (emcmake works too when the emsdk environment is already sourced.)
#
# Produces engine.wasm (cinux) or engine-rv64.wasm (cppos-virt).
# Both are standalone reactors with no Emscripten JS glue.

# Guest RAM comes from the machine description's [wasm] section, so the
# CMake recipe and the C++ side cannot disagree. CMake variables are NOT
# interpolated into the python source: the machine name travels via env,
# keeping quotes and braces out of each other's hair.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/machines/${MICRO_FORGE_MACHINE}.toml"
    "${CMAKE_SOURCE_DIR}/scripts/gen/gen_wasm_exports.py")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
        "MICRO_FORGE_MACHINE=${MICRO_FORGE_MACHINE}"
        "${MICRO_FORGE_PYTHON3}" "${CMAKE_SOURCE_DIR}/scripts/gen/read_wasm_ram.py"
    OUTPUT_VARIABLE GUEST_RAM_MB
    RESULT_VARIABLE ram_result
)
if(NOT ram_result EQUAL 0)
    message(FATAL_ERROR "cannot read wasm guest RAM from machines/${MICRO_FORGE_MACHINE}.toml")
endif()
string(STRIP "${GUEST_RAM_MB}" GUEST_RAM_MB)

if(MICRO_FORGE_MACHINE STREQUAL "cppos-virt")
    set(ENGINE_NAME engine-rv64)
    set(MACHINE_LIB micro_forge_cppos)
    set(LOADER "${CMAKE_SOURCE_DIR}/example/cppos/cppos_loader.cpp")
    set(ABI_SOURCES "${CMAKE_SOURCE_DIR}/src/wasm/cppos/exports.cpp")
    # Physical 0x80000000 is the start of an owned RAM buffer per instance.
    # Reserving a literal 2 GiB hole in the browser would serve no purpose.
    set(GLOBAL_BASE 1024)
    math(EXPR INITIAL_MEMORY "(${GUEST_RAM_MB} + 32) * 1024 * 1024")
else()
    set(ENGINE_NAME engine)
    set(MACHINE_LIB micro_forge)
    set(LOADER "${CMAKE_SOURCE_DIR}/example/cinux/cinux_loader.cpp")
    set(ABI_SOURCES
        ${CMAKE_SOURCE_DIR}/src/wasm/exports.cpp
        ${CMAKE_SOURCE_DIR}/src/wasm/instance_table.cpp
        ${CMAKE_SOURCE_DIR}/src/wasm/bridge.cpp
        ${CMAKE_SOURCE_DIR}/src/wasm/block_runner.cpp)
    # PC memory starts at linear offset zero, followed by LFB and a margin.
    math(EXPR GLOBAL_BASE "${GUEST_RAM_MB} * 1024 * 1024 + 0x400000 + 0x1000000")
    math(EXPR INITIAL_MEMORY "${GLOBAL_BASE} + 0x1000000")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ABI_SOURCES})

# LTO: LLVM must see the hot loop and helpers across translation units.
# Keep an opt-out for controlled comparisons.
set(WASM_LTO "1" CACHE STRING "1 = -flto, 0 = plain")
set(WASM_PROFILE "0" CACHE STRING "1 = --profiling-funcs for V8 profiles")

# Export list derives from the sources (scripts/gen/gen_wasm_exports.py),
# so the ABI surface and the link line cannot drift apart. _malloc/_free
# are the Emscripten allocator entries the standalone module needs.
set(EXPORTS_OUT "${CMAKE_BINARY_DIR}/exports.list")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
        "WASM_EXPORTS_OUT=${EXPORTS_OUT}"
        "${MICRO_FORGE_PYTHON3}" "${CMAKE_SOURCE_DIR}/scripts/gen/gen_wasm_exports.py" ${ABI_SOURCES}
    RESULT_VARIABLE exports_result
)
if(NOT exports_result EQUAL 0)
    message(FATAL_ERROR "wasm export list generation failed")
endif()
file(STRINGS "${EXPORTS_OUT}" EXPORT_NAMES)
list(TRANSFORM EXPORT_NAMES PREPEND "_")
list(JOIN EXPORT_NAMES "," EXPORTS_CSV)

add_executable(mf-engine ${ABI_SOURCES} ${LOADER})
target_link_libraries(mf-engine PRIVATE ${MACHINE_LIB})
target_compile_definitions(mf-engine PRIVATE GUEST_RAM_MB=${GUEST_RAM_MB})
target_include_directories(mf-engine PRIVATE ${CMAKE_SOURCE_DIR}/example)
set_target_properties(mf-engine PROPERTIES
    OUTPUT_NAME "${ENGINE_NAME}"
    SUFFIX ".wasm"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

# The engine already avoids exceptions and RTTI (std::expected everywhere);
# the flags mainly guard against regressions in the freestanding target.
target_compile_options(mf-engine PRIVATE -fno-exceptions -fno-rtti)
if(WASM_LTO)
    target_compile_options(mf-engine PRIVATE -flto)
    target_link_options(mf-engine PRIVATE -flto)
endif()

target_link_options(mf-engine PRIVATE
    -sSTANDALONE_WASM
    --no-entry
    "-sINITIAL_MEMORY=${INITIAL_MEMORY}"
    "-sMAXIMUM_MEMORY=4GB"
    -sALLOW_MEMORY_GROWTH=1
    "-sTOTAL_STACK=262144"
    "-sEXPORTED_FUNCTIONS=${EXPORTS_CSV},_malloc,_free"
    "-Wl,--global-base=${GLOBAL_BASE}"
    -Wl,--export-memory
    -Wl,--growable-table
)
if(WASM_PROFILE)
    target_link_options(mf-engine PRIVATE --profiling-funcs)
endif()
