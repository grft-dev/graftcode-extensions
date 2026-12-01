set(target_name RocketmqPlugin)

add_library(${target_name} SHARED
    TransportRocketmq.cpp
    RocketmqConfig.cpp
    RocketmqClient.cpp
    RocketmqServer.cpp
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

# apache/rocketmq-clients cpp-5.1.1 is the RocketMQ 5.x gRPC client. It does not
# vendor gRPC. On Windows the static triplet supplies gRPC, protobuf, abseil,
# and OpenSSL built with /MT. Program Files OpenSSL is /MD and cannot be mixed in.
set(_graftcode_vcpkg OFF)
if(CMAKE_TOOLCHAIN_FILE MATCHES "[Vv]cpkg")
    set(_graftcode_vcpkg ON)
endif()

if(_graftcode_vcpkg)
    find_package(protobuf CONFIG REQUIRED)
    find_package(gRPC CONFIG REQUIRED)
    find_package(absl CONFIG REQUIRED)
    find_package(OpenSSL REQUIRED)
else()
    find_package(protobuf 3.19 CONFIG QUIET)
    find_package(gRPC 1.46 CONFIG QUIET)
    find_package(absl CONFIG QUIET)
    find_package(OpenSSL QUIET)
endif()

if(NOT TARGET protobuf::libprotobuf OR NOT TARGET gRPC::grpc++ OR NOT TARGET absl::base OR NOT TARGET OpenSSL::SSL)
    message(FATAL_ERROR
        "RocketMQ client cpp-5.1.1 needs protobuf, gRPC (>= 1.46), abseil, and OpenSSL. "
        "On Windows pass the vcpkg toolchain and the static triplet, for example "
        "-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake "
        "-DVCPKG_TARGET_TRIPLET=x64-windows-static. "
        "communication-plugins/rocketmq/vcpkg.json lists grpc[codegen].")
endif()

if(NOT TARGET gRPC::grpc_cpp_plugin)
    message(FATAL_ERROR "gRPC::grpc_cpp_plugin was not found. Install grpc with the codegen feature.")
endif()

set(BUILD_EXAMPLES OFF CACHE BOOL "Skip rocketmq examples" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "Skip rocketmq unit tests" FORCE)

FetchContent_Declare(
    rocketmq_src
    GIT_REPOSITORY https://github.com/apache/rocketmq-clients.git
    GIT_TAG cpp-5.1.1
    GIT_SHALLOW TRUE
    GIT_SUBMODULES protos
)
FetchContent_GetProperties(rocketmq_src)
if(NOT rocketmq_src_POPULATED)
    FetchContent_Populate(rocketmq_src)
endif()

if(MSVC)
    add_compile_options(/bigobj)
endif()
add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)

execute_process(
    COMMAND ${CMAKE_COMMAND} -DROCKETMQ_CPP=${rocketmq_src_SOURCE_DIR}/cpp -P "${CMAKE_SOURCE_DIR}/cmake/patch-rocketmq-src.cmake"
    COMMAND_ERROR_IS_FATAL ANY
)

add_subdirectory("${rocketmq_src_SOURCE_DIR}/cpp" "${rocketmq_src_BINARY_DIR}" EXCLUDE_FROM_ALL)
if(TARGET rocketmq_shared)
    set_target_properties(rocketmq_shared PROPERTIES EXCLUDE_FROM_ALL TRUE)
endif()

if(NOT TARGET rocketmq)
    message(FATAL_ERROR "rocketmq static library was not created")
endif()

target_compile_definitions(${target_name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    target_compile_options(${target_name} PRIVATE /bigobj)
endif()

target_link_libraries(${target_name} PRIVATE rocketmq api nlohmann_json::nlohmann_json)

if(WIN32)
    target_link_libraries(${target_name} PRIVATE ws2_32 crypt32 bcrypt rpcrt4)
endif()
if(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    target_link_libraries(${target_name} PRIVATE Threads::Threads)
endif()
