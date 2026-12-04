if(NOT DEFINED AERON_SRC)
    message(FATAL_ERROR "AERON_SRC is required")
endif()

set(thread_c "${AERON_SRC}/aeron-client/src/main/c/concurrent/aeron_thread.c")
set(thread_h "${AERON_SRC}/aeron-client/src/main/c/concurrent/aeron_thread.h")
set(atomic_h "${AERON_SRC}/aeron-client/src/main/c/concurrent/aeron_atomic.h")
set(atomic64_h "${AERON_SRC}/aeron-client/src/main/c/concurrent/aeron_atomic64_msvc.h")
set(platform_h "${AERON_SRC}/aeron-client/src/main/c/util/aeron_platform.h")
set(dlopen_c "${AERON_SRC}/aeron-client/src/main/c/util/aeron_dlopen.c")
foreach(required IN ITEMS "${thread_c}" "${thread_h}" "${atomic_h}" "${atomic64_h}" "${platform_h}" "${dlopen_c}")
    if(NOT EXISTS "${required}")
        message(FATAL_ERROR "Aeron source was not populated: ${required}")
    endif()
endforeach()

# Apple Clang defines __APPLE__, never Darwin. 1.46.7 uses defined(Darwin)
# for the one-argument pthread_setname_np, so the check is false on macOS.
file(GLOB_RECURSE aeron_sources LIST_DIRECTORIES false
    "${AERON_SRC}/*.c"
    "${AERON_SRC}/*.h")
foreach(source IN LISTS aeron_sources)
    file(READ "${source}" text)
    string(REPLACE "defined(Darwin)" "defined(__APPLE__)" patched "${text}")
    if(NOT patched STREQUAL text)
        file(WRITE "${source}" "${patched}")
    endif()
endforeach()

file(READ "${platform_h}" platform_text)
set(platform_original "${platform_text}")
string(REGEX REPLACE
    "#if defined\\(_M_X64\\)[ \t]*[\r\n]+[ \t]*#define AERON_CPU_X64 1[ \t]*[\r\n]+[ \t]*#else[ \t]*[\r\n]+[ \t]*#error Unsupported CPU!"
    "#if defined(_M_X64)\n        #define AERON_CPU_X64 1\n    #elif defined(_M_ARM64)\n        #define AERON_CPU_ARM 1\n    #else\n        #error Unsupported CPU!"
    platform_text "${platform_text}")
if(NOT platform_text STREQUAL platform_original)
    file(WRITE "${platform_h}" "${platform_text}")
endif()
if(NOT platform_text MATCHES "_M_ARM64")
    message(FATAL_ERROR "Aeron 1.46.7 aeron_platform.h did not gain an _M_ARM64 CPU case")
endif()

# MSVC atomics are Interlocked* and exist on ARM64. The stock header only
# accepts AERON_CPU_X64, so Windows ARM hits #error Unsupported platform!
file(READ "${atomic_h}" atomic_text)
set(atomic_msvc_arm "defined(AERON_COMPILER_MSVC) && (defined(AERON_CPU_X64) || defined(AERON_CPU_ARM))")
if(NOT atomic_text MATCHES "AERON_COMPILER_MSVC\\) && \\(defined\\(AERON_CPU_X64\\) \\|\\| defined\\(AERON_CPU_ARM\\)\\)")
    set(atomic_original "${atomic_text}")
    string(REPLACE
        "defined(AERON_COMPILER_MSVC) && defined(AERON_CPU_X64)"
        "${atomic_msvc_arm}"
        atomic_text "${atomic_text}")
    if(atomic_text STREQUAL atomic_original)
        message(FATAL_ERROR "Aeron 1.46.7 aeron_atomic.h has no MSVC x64 branch to extend")
    endif()
    file(WRITE "${atomic_h}" "${atomic_text}")
endif()

# _InlineInterlockedAdd* is an x86/x64 compiler intrinsic. On ARM64 it is an
# unresolved external. _InterlockedExchangeAdd* exists on both and returns the
# value before the add, which is what the macros compute by subtracting value.
file(READ "${atomic64_h}" atomic64_text)
if(NOT atomic64_text MATCHES "_InterlockedExchangeAdd64")
    set(atomic64_original "${atomic64_text}")
    string(REPLACE
        "_InlineInterlockedAdd64((long long volatile *)&current, (long long)value) - value"
        "_InterlockedExchangeAdd64((long long volatile *)&current, (long long)value)"
        atomic64_text "${atomic64_text}")
    string(REPLACE
        "_InlineInterlockedAdd((long volatile *)&current, (long)value) - value"
        "_InterlockedExchangeAdd((long volatile *)&current, (long)value)"
        atomic64_text "${atomic64_text}")
    if(atomic64_text STREQUAL atomic64_original)
        message(FATAL_ERROR "Aeron 1.46.7 aeron_atomic64_msvc.h has no _InlineInterlockedAdd macros")
    endif()
    file(WRITE "${atomic64_h}" "${atomic64_text}")
endif()

# FreeLibrary exists on ARM64. The stock delete path only allows MSVC x64.
file(READ "${dlopen_c}" dlopen_text)
set(dlopen_msvc_arm "defined(AERON_COMPILER_MSVC) && (defined(AERON_CPU_X64) || defined(AERON_CPU_ARM))")
if(NOT dlopen_text MATCHES "FreeLibrary")
    message(FATAL_ERROR "Aeron 1.46.7 aeron_dlopen.c has no FreeLibrary call")
endif()
if(NOT dlopen_text MATCHES "AERON_COMPILER_MSVC\\) && \\(defined\\(AERON_CPU_X64\\) \\|\\| defined\\(AERON_CPU_ARM\\)\\)")
    set(dlopen_original "${dlopen_text}")
    string(REPLACE
        "defined(AERON_COMPILER_MSVC) && defined(AERON_CPU_X64)"
        "${dlopen_msvc_arm}"
        dlopen_text "${dlopen_text}")
    if(dlopen_text STREQUAL dlopen_original)
        message(FATAL_ERROR "Aeron 1.46.7 aeron_dlopen.c has no MSVC x64 FreeLibrary guard")
    endif()
    file(WRITE "${dlopen_c}" "${dlopen_text}")
endif()

# _mm_pause is an x86 intrinsic. YieldProcessor() is the per-arch pause in winnt.h.
file(READ "${thread_h}" thread_header)
if(NOT thread_header MATCHES "proc_yield YieldProcessor")
    set(thread_header_original "${thread_header}")
    string(REPLACE
        "#define proc_yield _mm_pause"
        "#if defined(AERON_CPU_ARM)\n#define proc_yield YieldProcessor\n#else\n#define proc_yield _mm_pause\n#endif"
        thread_header "${thread_header}")
    if(thread_header STREQUAL thread_header_original)
        message(FATAL_ERROR "Aeron 1.46.7 aeron_thread.h has no proc_yield _mm_pause define")
    endif()
    file(WRITE "${thread_h}" "${thread_header}")
endif()
