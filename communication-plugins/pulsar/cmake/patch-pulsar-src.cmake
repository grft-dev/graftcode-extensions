if(NOT DEFINED PULSAR_SRC)
    message(FATAL_ERROR "PULSAR_SRC is required")
endif()

set(schema "${PULSAR_SRC}/lib/ProtobufNativeSchema.cc")
if(NOT EXISTS "${schema}")
    message(FATAL_ERROR "pulsar source was not populated: ${schema}")
endif()

file(READ "${schema}" text)
set(original "${text}")
string(REGEX REPLACE
    "const std::string rootMessageTypeName = descriptor->full_name\\(\\);"
    "const std::string rootMessageTypeName(descriptor->full_name());"
    text "${text}")
string(REGEX REPLACE
    "const std::string rootFileDescriptorName = fileDescriptor->name\\(\\);"
    "const std::string rootFileDescriptorName(fileDescriptor->name());"
    text "${text}")
if(NOT text STREQUAL original)
    file(WRITE "${schema}" "${text}")
endif()

# crc32c_initialize() calls __cpuid for every MSVC build. That intrinsic is
# x86-only, so Windows ARM fails while the GCC path already skips it.
set(sse42 "${PULSAR_SRC}/lib/checksum/crc32c_sse42.cc")
if(NOT EXISTS "${sse42}")
    message(FATAL_ERROR "pulsar source was not populated: ${sse42}")
endif()
file(READ "${sse42}" sse_text)
if(NOT sse_text MATCHES "_M_X64\\) \\|\\| defined\\(_M_IX86\\)")
    set(sse_original "${sse_text}")
    string(REPLACE
        "#ifdef _MSC_VER\n        const uint32_t cpuid_ecx_sse42"
        "#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))\n        const uint32_t cpuid_ecx_sse42"
        sse_text "${sse_text}")
    if(sse_text STREQUAL sse_original)
        message(FATAL_ERROR "pulsar crc32c_sse42.cc has no MSVC __cpuid branch")
    endif()
    file(WRITE "${sse42}" "${sse_text}")
endif()
