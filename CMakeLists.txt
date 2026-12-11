cmake_minimum_required(VERSION "4.0")

project("AOO")

#------------Basic-----------------
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CMAKE_FIND_USE_PACKAGE_REGISTRY FALSE)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY FALSE)
set(CMAKE_SUPPRESS_REGENERATION ON CACHE BOOL "" FORCE)
#----------------------------------

#--------------Tweaks--------------
include(CheckIPOSupported)
check_ipo_supported(RESULT linkTimeOptimizationSupported)
if(linkTimeOptimizationSupported)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
endif()

add_library(ScopedFlags INTERFACE)
if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"))
    message("Using MSVC / clang-cl")
    target_compile_options(ScopedFlags INTERFACE
        $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>
        $<$<COMPILE_LANGUAGE:CXX>:/Zc:preprocessor>
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
    )
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    message("Using clang / clang-cl")
    add_compile_options(
        # I hate clang
        # —Yes I know about `-Wno-error` but I don't want to disable all warnings as errors.
        # If you run into some warnings that does not exist in this list, please add it here via PR.
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-command-line-argument>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unqualified-std-cast-call>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-variable>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-macro-redefined>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-missing-field-initializers>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-invalid-offsetof>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-function>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-private-field>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-but-set-variable>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-missing-braces>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-macro-redefined>
    )
endif()

if(WIN32)
    #Override everything to Windows 10 SDK
    add_compile_options(
        $<$<COMPILE_LANGUAGE:C,CXX>:/U_WIN32_WINNT>
        $<$<COMPILE_LANGUAGE:C,CXX>:/UWINVER>
        $<$<COMPILE_LANGUAGE:C,CXX>:/UNTDDI_VERSION>
    )
    add_compile_definitions(
        $<$<COMPILE_LANGUAGE:C,CXX>:WIN32_LEAN_AND_MEAN>
        $<$<COMPILE_LANGUAGE:C,CXX>:NOMINMAX>
        $<$<COMPILE_LANGUAGE:C,CXX>:_WIN32_WINNT=0x0A00>
        $<$<COMPILE_LANGUAGE:C,CXX>:WINVER=0x0A00>
        $<$<COMPILE_LANGUAGE:C,CXX>:NTDDI_VERSION=0x0A000000>
    )
endif()
#----------------------------------

#------------Clangd----------------
set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE INTERNAL "")
#----------------------------------

set(imathIncludeDir libs/llvm/polly/lib/External/isl)
add_library(aoo_imath STATIC
    ${imathIncludeDir}/imath/imath.c
    ${imathIncludeDir}/imath/imrat.c
)
target_include_directories(aoo_imath SYSTEM INTERFACE ${imathIncludeDir})

add_library(aoo_frontend INTERFACE)
target_include_directories(aoo_frontend INTERFACE src/frontend)
target_compile_features(aoo_frontend INTERFACE cxx_std_23)
target_compile_definitions(aoo_frontend INTERFACE $<IF:$<CONFIG:Debug>,AOO_DEBUG,AOO_RELEASE>)
target_link_libraries(aoo_frontend INTERFACE ScopedFlags aoo_imath)

if(WIN32)
    target_link_libraries(aoo_frontend INTERFACE icu)
else()
    find_package(ICU REQUIRED COMPONENTS uc)
    target_link_libraries(aoo_frontend INTERFACE ICU::uc)
endif()

# Compile the vendored libraries with LLVM's supported dialect. The AOO
# translation units, including those that consume LLVM headers, use C++23.
block()
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)
    if(CMAKE_SYSTEM_NAME STREQUAL CMAKE_HOST_SYSTEM_NAME AND
       CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND
       CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
        set(CMAKE_CROSSCOMPILING FALSE)
    endif()
    set(LLVM_TARGETS_TO_BUILD "X86;AArch64" CACHE STRING "AOO backend targets")
    set(LLVM_ENABLE_PROJECTS "clang;lld" CACHE STRING "LLVM subprojects used by aooc")
    unset(CLANG_ENABLE_ARCMT CACHE) # Remove the obsolete option from existing build trees.
    foreach(option IN ITEMS LLVM_INCLUDE_TESTS LLVM_INCLUDE_EXAMPLES LLVM_INCLUDE_BENCHMARKS
            LLVM_ENABLE_BINDINGS LLVM_ENABLE_DIA_SDK LLVM_INCLUDE_DOCS
            CLANG_INCLUDE_TESTS CLANG_INCLUDE_DOCS CLANG_ENABLE_STATIC_ANALYZER
            CLANG_ENABLE_OBJC_REWRITER)
        set(${option} OFF CACHE BOOL "")
    endforeach()
    add_subdirectory(libs/llvm/llvm EXCLUDE_FROM_ALL)
endblock()

add_library(aoo_compiler INTERFACE)
target_include_directories(aoo_compiler INTERFACE src libs/cli11/include)
target_include_directories(aoo_compiler SYSTEM INTERFACE
    libs/llvm/llvm/include
    ${CMAKE_CURRENT_BINARY_DIR}/libs/llvm/llvm/include
    libs/llvm/lld/include
    libs/llvm/clang/include
    ${CMAKE_CURRENT_BINARY_DIR}/libs/llvm/llvm/tools/clang/include
)
target_link_libraries(aoo_compiler INTERFACE aoo_frontend lldCOFF LLVMX86CodeGen LLVMX86AsmParser LLVMPasses clangFrontend clangCodeGen)

add_executable(aooc src/main.cpp)
target_link_libraries(aooc PRIVATE aoo_compiler)

# Give clangd exact commands for standalone headers and C import fixtures.
# Otherwise it can infer flags from similarly named LLVM sources.
if(CMAKE_EXPORT_COMPILE_COMMANDS)
    file(GLOB_RECURSE aooHeaders "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp")
    file(GLOB_RECURSE cFixtures "${CMAKE_CURRENT_SOURCE_DIR}/tools/fixtures/*.c" "${CMAKE_CURRENT_SOURCE_DIR}/tools/fixtures/*.h")
    add_library(aoo_clangd OBJECT EXCLUDE_FROM_ALL ${aooHeaders} ${cFixtures})
    set_source_files_properties(${aooHeaders} PROPERTIES LANGUAGE CXX HEADER_FILE_ONLY OFF)
    set_source_files_properties(${cFixtures} PROPERTIES LANGUAGE C HEADER_FILE_ONLY OFF)
    set_target_properties(aoo_clangd PROPERTIES C_STANDARD 17)
    target_link_libraries(aoo_clangd PRIVATE aoo_compiler)
endif()