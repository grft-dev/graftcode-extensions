if(NOT DEFINED AERON_SRC)
    message(FATAL_ERROR "AERON_SRC is required")
endif()

set(thread_c "${AERON_SRC}/aeron-client/src/main/c/concurrent/aeron_thread.c")
set(platform_h "${AERON_SRC}/aeron-client/src/main/c/util/aeron_platform.h")
foreach(required IN ITEMS "${thread_c}" "${platform_h}")
    if(NOT EXISTS "${required}")
        message(FATAL_ERROR "Aeron source was not populated: ${required}")
    endif()
endforeach()

file(READ "${thread_c}" thread_text)
set(thread_original "${thread_text}")
string(REPLACE
    "#if defined(Darwin)"
    "#if defined(__APPLE__)"
    thread_text "${thread_text}")
if(NOT thread_text STREQUAL thread_original)
    file(WRITE "${thread_c}" "${thread_text}")
endif()

file(READ "${platform_h}" platform_text)
set(platform_original "${platform_text}")
string(REGEX REPLACE
    "#if defined\\(_M_X64\\)[ \t]*[\r\n]+[ \t]*#define AERON_CPU_X64 1[ \t]*[\r\n]+[ \t]*#else[ \t]*[\r\n]+[ \t]*#error Unsupported CPU!"
    "#if defined(_M_X64)\n        #define AERON_CPU_X64 1\n    #elif defined(_M_ARM64)\n        #define AERON_CPU_ARM 1\n    #else\n        #error Unsupported CPU!"
    platform_text "${platform_text}")
if(NOT platform_text STREQUAL platform_original)
    file(WRITE "${platform_h}" "${platform_text}")
endif()
