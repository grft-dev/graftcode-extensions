set(target_name MalamutePlugin)

add_library(${target_name} SHARED
	"TransportMalamute.cpp"
	"MalamuteClient.cpp"
	"MalamuteServer.cpp"
	"MalamuteProtocol.cpp"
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

# Same static libzmq set as the ZeroMQ plugin, fetched into this plugin only.
set(BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC ON CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZMQ_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ENABLE_DRAFTS OFF CACHE BOOL "" FORCE)
set(ENABLE_WS OFF CACHE BOOL "" FORCE)
set(WITH_TLS OFF CACHE BOOL "" FORCE)
set(WITH_LIBSODIUM OFF CACHE BOOL "" FORCE)
set(WITH_LIBSODIUM_STATIC OFF CACHE BOOL "" FORCE)
set(ENABLE_CURVE OFF CACHE BOOL "" FORCE)
set(WITH_DOC OFF CACHE BOOL "" FORCE)
set(WITH_DOCS OFF CACHE BOOL "" FORCE)
set(ENABLE_PRECOMPILED OFF CACHE BOOL "" FORCE)
set(ENABLE_CPACK OFF CACHE BOOL "" FORCE)
set(WITH_PERF_TOOL OFF CACHE BOOL "" FORCE)
set(LIBZMQ_PEDANTIC OFF CACHE BOOL "" FORCE)
set(LIBZMQ_WERROR OFF CACHE BOOL "" FORCE)
set(ENABLE_ANALYSIS OFF CACHE BOOL "" FORCE)
set(WITH_OPENPGM OFF CACHE BOOL "" FORCE)
set(WITH_NORM OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
	libzmq
	GIT_REPOSITORY https://github.com/zeromq/libzmq.git
	GIT_TAG v4.3.5
	GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(libzmq)
if(NOT TARGET libzmq-static)
	message(FATAL_ERROR "libzmq-static was not produced; static link is required")
endif()

FetchContent_Declare(
	cppzmq
	GIT_REPOSITORY https://github.com/zeromq/cppzmq.git
	GIT_TAG v4.10.0
	GIT_SHALLOW TRUE
)
# Headers only. cppzmq's own CMake links both libzmq and libzmq-static.
FetchContent_GetProperties(cppzmq)
if(NOT cppzmq_POPULATED)
	FetchContent_Populate(cppzmq)
endif()

target_include_directories(${target_name} PUBLIC "${cppzmq_SOURCE_DIR}")
target_compile_definitions(${target_name} PUBLIC ZMQ_STATIC)
target_link_libraries(${target_name} PUBLIC libzmq-static nlohmann_json::nlohmann_json)

if(WIN32)
	# libzmq's CMake links these with the plain signature, so they do not propagate.
	target_link_libraries(${target_name} PUBLIC ws2_32 iphlpapi rpcrt4)
endif()

set(MALAMUTE_CPPZMQ_INCLUDE "${cppzmq_SOURCE_DIR}" PARENT_SCOPE)
