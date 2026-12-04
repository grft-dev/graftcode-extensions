if(NOT DEFINED ROCKETMQ_CPP)
    message(FATAL_ERROR "ROCKETMQ_CPP is required")
endif()

set(lists "${ROCKETMQ_CPP}/CMakeLists.txt")
if(NOT EXISTS "${lists}")
    message(FATAL_ERROR "rocketmq C++ client was not populated: ${lists}")
endif()

file(READ "${lists}" text)
set(original "${text}")
string(REPLACE
    "set(CMAKE_CXX_STANDARD 11)"
    "set(CMAKE_CXX_STANDARD 17)"
    text "${text}")
# cpp-5.1.1 asks for protobuf 3.19 and OpenSSL 1.1. vcpkg supplies protobuf 36
# and OpenSSL 3, which CMake rejects as a different major version.
string(REPLACE
    "find_package(protobuf 3.19 CONFIG REQUIRED)"
    "find_package(protobuf CONFIG REQUIRED)"
    text "${text}")
string(REPLACE
    "find_package(OpenSSL 1.1 REQUIRED)"
    "find_package(OpenSSL REQUIRED)"
    text "${text}")
# Abseil 2026 keeps only ABSL_LOCKS_EXCLUDED / ABSL_GUARDED_BY. The 5.1.1
# client still uses the unprefixed names, so force them to empty macros on
# every compiler. GCC and Clang otherwise parse LOCKS_EXCLUDED as a function.
if(NOT text MATCHES "msvc_annotations.h")
    string(REPLACE
        "find_package(absl REQUIRED)"
        "find_package(absl REQUIRED)\nif(MSVC)\n  add_compile_options(/FI\"\${CMAKE_CURRENT_SOURCE_DIR}/msvc_annotations.h\")\nelse()\n  add_compile_options(-include \"\${CMAKE_CURRENT_SOURCE_DIR}/msvc_annotations.h\")\nendif()"
        text "${text}")
endif()
if(NOT text STREQUAL original)
    file(WRITE "${lists}" "${text}")
endif()

file(WRITE "${ROCKETMQ_CPP}/msvc_annotations.h"
"#pragma once
#ifndef LOCKS_EXCLUDED
#define LOCKS_EXCLUDED(...)
#endif
#ifndef GUARDED_BY
#define GUARDED_BY(x)
#endif
#ifndef ACQUIRED_AFTER
#define ACQUIRED_AFTER(...)
#endif
#ifndef ACQUIRED_BEFORE
#define ACQUIRED_BEFORE(...)
#endif
")

# Protobuf 36 returns absl::Status from JsonStringToMessage. The 5.1.1 client
# still names the removed google::protobuf::util::Status type.
set(credentials "${ROCKETMQ_CPP}/source/base/CredentialsProvider.cpp")
file(READ "${credentials}" credentials_text)
set(credentials_original "${credentials_text}")
string(REPLACE
    "google::protobuf::util::Status"
    "absl::Status"
    credentials_text "${credentials_text}")
if(NOT credentials_text STREQUAL credentials_original)
    file(WRITE "${credentials}" "${credentials_text}")
endif()

set(fifo "${ROCKETMQ_CPP}/source/rocketmq/include/FifoProducerPartition.h")
file(READ "${fifo}" fifo_text)
set(fifo_original "${fifo_text}")
string(REPLACE
    "#include \"absl/base/internal/thread_annotations.h\""
    "#include \"absl/base/thread_annotations.h\""
    fifo_text "${fifo_text}")
if(NOT fifo_text STREQUAL fifo_original)
    file(WRITE "${fifo}" "${fifo_text}")
endif()

# cpp/proto/*.proto are symlinks into the protos submodule. Windows git checks
# them out as text files containing the relative target, which protoc rejects.
get_filename_component(rocketmq_repo "${ROCKETMQ_CPP}" DIRECTORY)
set(real_proto "${rocketmq_repo}/protos/apache/rocketmq/v2/definition.proto")
if(NOT EXISTS "${real_proto}")
    execute_process(
        COMMAND git submodule update --init --recursive protos
        WORKING_DIRECTORY "${rocketmq_repo}"
        COMMAND_ERROR_IS_FATAL ANY)
endif()
set(proto_dir "${ROCKETMQ_CPP}/proto/apache/rocketmq/v2")
foreach(name admin definition service)
    set(stub "${proto_dir}/${name}.proto")
    file(READ "${stub}" body)
    string(STRIP "${body}" body)
    if(body MATCHES "^\\.\\./")
        get_filename_component(real "${proto_dir}/${body}" ABSOLUTE)
        file(READ "${real}" real_body)
        file(WRITE "${stub}" "${real_body}")
    endif()
endforeach()
