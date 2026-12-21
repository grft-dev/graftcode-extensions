set(target_name PulsarPlugin)

add_library(${target_name} SHARED
    TransportPulsar.cpp
    PulsarClient.cpp
    PulsarServer.cpp
)

target_include_directories(${target_name} PUBLIC
    "${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

include(FetchContent)

FetchContent_Declare(
    json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG v3.12.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(json)

# pulsar-client-cpp v3.6.0 CMake is the top-level project: it shells out to
# `cat`, and on CMake 4 FindBoost is gone. Fetch the tag and compile the
# static library here so protobuf, curl, OpenSSL, zlib, and zstd link into
# this plugin. The first configure needs network access.
FetchContent_Declare(
    pulsar_src
    GIT_REPOSITORY https://github.com/apache/pulsar-client-cpp.git
    GIT_TAG v3.6.0
    GIT_SHALLOW TRUE
)
FetchContent_Declare(
    asio
    GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
    GIT_TAG asio-1-31-0
    GIT_SHALLOW TRUE
)
FetchContent_GetProperties(pulsar_src)
if(NOT pulsar_src_POPULATED)
    FetchContent_Populate(pulsar_src)
endif()
FetchContent_GetProperties(asio)
if(NOT asio_POPULATED)
    FetchContent_Populate(asio)
endif()
# asio-1-31-0 stays pinned: pulsar 3.6.0 still uses io_service. The patch
# rewrites rfc2818_verification.ipp so OpenSSL 3.5+ opaque ASN1_STRING compiles.
execute_process(
    COMMAND ${CMAKE_COMMAND} -DASIO_SRC=${asio_SOURCE_DIR} -P "${CMAKE_SOURCE_DIR}/cmake/patch-asio.cmake"
    COMMAND_ERROR_IS_FATAL ANY
)
# Protobuf 22+ returns std::string_view. MSVC's std::string constructor from
# string_view is explicit, so pulsar 3.6.0 copy-initialization does not compile.
execute_process(
    COMMAND ${CMAKE_COMMAND} -DPULSAR_SRC=${pulsar_src_SOURCE_DIR} -P "${CMAKE_SOURCE_DIR}/cmake/patch-pulsar-src.cmake"
    COMMAND_ERROR_IS_FATAL ANY
)

set(_graftcode_vcpkg OFF)
if(CMAKE_TOOLCHAIN_FILE MATCHES "[Vv]cpkg")
    set(_graftcode_vcpkg ON)
endif()

if(_graftcode_vcpkg)
    find_package(Boost CONFIG REQUIRED COMPONENTS regex serialization date_time)
    find_package(CURL CONFIG REQUIRED)
    find_package(ZLIB REQUIRED)
    find_package(OpenSSL REQUIRED)
    find_package(protobuf CONFIG REQUIRED)
    find_package(zstd CONFIG REQUIRED)
    find_package(Snappy CONFIG REQUIRED)
    if(WIN32)
        find_package(dlfcn-win32 CONFIG REQUIRED)
    endif()
else()
    # zlib, zstd and snappy are archived into the shared plugin. x86_64
    # refuses a non-PIC .a inside a .so or .dylib; aarch64 often accepts it.
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SKIP_INSTALL_ALL ON)
    FetchContent_Declare(
        zlib
        GIT_REPOSITORY https://github.com/madler/zlib.git
        GIT_TAG v1.3.1
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(zlib)
    if(TARGET zlibstatic)
        set_target_properties(zlibstatic PROPERTIES POSITION_INDEPENDENT_CODE ON)
        if(NOT TARGET ZLIB::ZLIB)
            add_library(ZLIB::ZLIB ALIAS zlibstatic)
        endif()
    endif()

    set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
    set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
    if(MSVC)
        set(ZSTD_USE_STATIC_RUNTIME ON CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(
        zstd
        GIT_REPOSITORY https://github.com/facebook/zstd.git
        GIT_TAG v1.5.6
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR build/cmake
    )
    FetchContent_MakeAvailable(zstd)
    if(TARGET libzstd_static)
        set_target_properties(libzstd_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()

    set(SNAPPY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(SNAPPY_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(SNAPPY_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        snappy
        GIT_REPOSITORY https://github.com/google/snappy.git
        GIT_TAG 1.2.1
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(snappy)
    if(TARGET snappy AND NOT TARGET Snappy::snappy)
        add_library(Snappy::snappy ALIAS snappy)
    endif()
    if(TARGET snappy)
        set_target_properties(snappy PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()

    if(APPLE)
        if(EXISTS "/opt/homebrew/opt/openssl@3")
            list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/openssl@3")
        elseif(EXISTS "/usr/local/opt/openssl@3")
            list(APPEND CMAKE_PREFIX_PATH "/usr/local/opt/openssl@3")
        endif()
    endif()
    find_package(OpenSSL REQUIRED)
    find_package(CURL REQUIRED)
    find_package(protobuf CONFIG QUIET)
    if(NOT protobuf_FOUND AND NOT Protobuf_FOUND)
        find_package(Protobuf REQUIRED)
    endif()
    find_package(Boost CONFIG QUIET COMPONENTS regex serialization date_time)
    if(NOT Boost_FOUND)
        find_package(Boost REQUIRED COMPONENTS regex serialization date_time)
    endif()
endif()

if(TARGET zstd::libzstd_static)
    set(PULSAR_ZSTD zstd::libzstd_static)
elseif(TARGET zstd::libzstd)
    set(PULSAR_ZSTD zstd::libzstd)
elseif(TARGET libzstd_static)
    set(PULSAR_ZSTD libzstd_static)
else()
    message(FATAL_ERROR "zstd static library was not found")
endif()

if(NOT TARGET Snappy::snappy)
    message(FATAL_ERROR "Snappy was not found")
endif()
if(NOT TARGET protobuf::libprotobuf)
    message(FATAL_ERROR "protobuf::libprotobuf was not found")
endif()

if(TARGET protobuf::protoc)
    set(PULSAR_PROTOC protobuf::protoc)
elseif(DEFINED Protobuf_PROTOC_EXECUTABLE AND NOT "${Protobuf_PROTOC_EXECUTABLE}" STREQUAL "")
    set(PULSAR_PROTOC "${Protobuf_PROTOC_EXECUTABLE}")
else()
    find_program(PULSAR_PROTOC_EXECUTABLE protoc REQUIRED)
    set(PULSAR_PROTOC "${PULSAR_PROTOC_EXECUTABLE}")
endif()

set(PULSAR_GEN "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${PULSAR_GEN}/include/pulsar")
set(PULSAR_CLIENT_VERSION "3.6.0")
set(PULSAR_CLIENT_VERSION_MACRO 3006000)
set(PVM_COMMENT "Generated from pulsar-client-cpp v3.6.0 for PulsarPlugin")
configure_file(
    "${pulsar_src_SOURCE_DIR}/templates/Version.h.in"
    "${PULSAR_GEN}/include/pulsar/Version.h"
    @ONLY
)

set(PULSAR_PB_CC "${PULSAR_GEN}/PulsarApi.pb.cc")
set(PULSAR_PB_H "${PULSAR_GEN}/PulsarApi.pb.h")
add_custom_command(
    OUTPUT "${PULSAR_PB_CC}" "${PULSAR_PB_H}"
    COMMAND ${PULSAR_PROTOC}
        --cpp_out=${PULSAR_GEN}
        -I "${pulsar_src_SOURCE_DIR}/proto"
        "${pulsar_src_SOURCE_DIR}/proto/PulsarApi.proto"
    DEPENDS "${pulsar_src_SOURCE_DIR}/proto/PulsarApi.proto"
    VERBATIM
)

file(GLOB PULSAR_LIB_SOURCES CONFIGURE_DEPENDS
    "${pulsar_src_SOURCE_DIR}/lib/*.cc"
    "${pulsar_src_SOURCE_DIR}/lib/lz4/*.cc"
    "${pulsar_src_SOURCE_DIR}/lib/checksum/*.cc"
    "${pulsar_src_SOURCE_DIR}/lib/stats/*.cc"
    "${pulsar_src_SOURCE_DIR}/lib/c/*.cc"
    "${pulsar_src_SOURCE_DIR}/lib/auth/*.cc"
    "${pulsar_src_SOURCE_DIR}/lib/auth/athenz/*.cc"
)

add_library(pulsar_static STATIC ${PULSAR_LIB_SOURCES} "${PULSAR_PB_CC}")
# crc32c_sse42.cc calls SSE4.2 and PCLMUL intrinsics. GCC and Clang reject
# those unless this translation unit is built with the matching target features.
if(NOT MSVC AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    set_source_files_properties(
        "${pulsar_src_SOURCE_DIR}/lib/checksum/crc32c_sse42.cc"
        PROPERTIES COMPILE_OPTIONS "-msse4.2;-mpclmul")
endif()
set_target_properties(pulsar_static PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(pulsar_static
    PUBLIC
        "${pulsar_src_SOURCE_DIR}/include"
        "${PULSAR_GEN}/include"
    PRIVATE
        "${pulsar_src_SOURCE_DIR}"
        "${PULSAR_GEN}"
        "${asio_SOURCE_DIR}/asio/include"
)
target_compile_definitions(pulsar_static
    PUBLIC
        PULSAR_STATIC
    PRIVATE
        BUILDING_PULSAR
        USE_ASIO
        HAS_ZSTD=1
        HAS_SNAPPY=1
        BOOST_ALL_NO_LIB
        BOOST_ALLOW_DEPRECATED_HEADERS
        CURL_STATICLIB
)
if(WIN32)
    target_compile_definitions(pulsar_static PRIVATE
        WIN32_LEAN_AND_MEAN
        NOGDI
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
        _WIN32_WINNT=0x0A00
    )
endif()
if(MSVC)
    target_compile_options(pulsar_static PRIVATE /W0 /wd4244 /wd4267 /wd4018 /wd4715 /wd4251 /wd4275 /wd4819)
else()
    target_compile_options(pulsar_static PRIVATE -w)
endif()

target_link_libraries(pulsar_static PUBLIC
    OpenSSL::SSL
    OpenSSL::Crypto
    CURL::libcurl
    ZLIB::ZLIB
    ${PULSAR_ZSTD}
    Snappy::snappy
    protobuf::libprotobuf
    Boost::regex
)
if(TARGET Boost::serialization)
    target_link_libraries(pulsar_static PUBLIC Boost::serialization)
endif()
if(TARGET Boost::date_time)
    target_link_libraries(pulsar_static PUBLIC Boost::date_time)
endif()
if(TARGET Boost::headers)
    target_link_libraries(pulsar_static PUBLIC Boost::headers)
endif()
if(WIN32)
    target_link_libraries(pulsar_static PUBLIC
        ws2_32
        crypt32
        bcrypt
        wldap32
        normaliz
        advapi32
        user32
        iphlpapi
        psapi
    )
    if(TARGET dlfcn-win32::dl)
        target_link_libraries(pulsar_static PUBLIC dlfcn-win32::dl)
    endif()
endif()
if(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    target_link_libraries(pulsar_static PUBLIC Threads::Threads)
endif()

target_link_libraries(${target_name} PRIVATE pulsar_static nlohmann_json::nlohmann_json)
target_compile_definitions(${target_name} PRIVATE PULSAR_STATIC)

if(WIN32)
    target_link_libraries(${target_name} PRIVATE ws2_32)
endif()
