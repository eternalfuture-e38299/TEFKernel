cmake_minimum_required(VERSION 3.28.3)
project(libffi VERSION 3.8.3 LANGUAGES C ASM)

include(CheckSymbolExists)
include(CMakePushCheckState)
cmake_push_check_state(RESET)
set(CMAKE_REQUIRED_DEFINITIONS -D_GNU_SOURCE)
check_symbol_exists(memfd_create "sys/mman.h" HAVE_MEMFD_CREATE)
cmake_pop_check_state()

# 平台源码组合对应上游 configure.host，项目只维护 CMake 集成。
set(VERSION ${PROJECT_VERSION})
set(FFI_VERSION_STRING ${PROJECT_VERSION})
set(FFI_VERSION_NUMBER 30803)
set(FFI_EXEC_TRAMPOLINE_TABLE 0)
set(HAVE_LONG_DOUBLE 1)

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" processor)
if(processor MATCHES "^(aarch64|arm64)$" AND NOT WIN32)
    set(TARGET AARCH64)
    set(arch aarch64)
    set(platform_sources ffi.c sysv.S)
    if(APPLE)
        set(FFI_EXEC_TRAMPOLINE_TABLE 1)
    endif()
elseif(processor MATCHES "^(x86_64|amd64|x86|i[3-6]86)$" OR (MINGW AND processor STREQUAL ""))
    set(arch x86)
    if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(TARGET X86_WIN64)
        set(platform_sources ffiw64.c win64.S)
    elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(TARGET X86_64)
        set(platform_sources ffi64.c unix64.S ffiw64.c win64.S)
    else()
        if(WIN32)
            set(TARGET X86_WIN32)
        elseif(APPLE)
            set(TARGET X86_DARWIN)
        else()
            set(TARGET X86)
        endif()
        set(platform_sources ffi.c sysv.S)
    endif()
else()
    message(FATAL_ERROR "Unsupported libffi target: ${CMAKE_SYSTEM_NAME}/${processor}")
endif()

configure_file(include/ffi.h.in include/ffi.h @ONLY)
configure_file(src/${arch}/ffitarget.h include/ffitarget.h COPYONLY)
configure_file(tef-fficonfig.h.in fficonfig.h @ONLY)

list(TRANSFORM platform_sources PREPEND "src/${arch}/")
add_library(libffi STATIC
    src/prep_cif.c
    src/types.c
    src/raw_api.c
    src/closures.c
    src/tramp.c
    ${platform_sources}
)
set_target_properties(libffi PROPERTIES POSITION_INDEPENDENT_CODE ON OUTPUT_NAME ffi)
target_include_directories(libffi
    PUBLIC "${CMAKE_CURRENT_BINARY_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_definitions(libffi PUBLIC FFI_STATIC_BUILD)
if(HAVE_MEMFD_CREATE)
    target_compile_definitions(libffi PRIVATE _GNU_SOURCE)
endif()
if(NOT WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 4 AND arch STREQUAL "x86")
    target_compile_options(libffi PRIVATE $<$<COMPILE_LANGUAGE:ASM>:-m32>)
endif()
