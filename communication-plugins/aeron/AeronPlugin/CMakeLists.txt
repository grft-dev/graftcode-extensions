# Aeron transport plugin. real-logic/aeron 1.46.7 C client and embedded media driver.
set(target_name AeronPlugin)

add_library(${target_name} SHARED
	"TransportAeron.cpp"
	"AeronClient.cpp"
	"AeronServer.cpp"
	"AeronConfig.cpp"
	"AeronMediaDriver.cpp"
)

target_include_directories(${target_name} PUBLIC
	"${CMAKE_SOURCE_DIR}/GraftcodePluginsInterfaces"
	"${CMAKE_CURRENT_SOURCE_DIR}"
)

include(FetchContent)

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
	json
	GIT_REPOSITORY https://github.com/nlohmann/json.git
	GIT_TAG v3.12.0
	GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(json)

# Pin real-logic/aeron 1.46.7. The top-level Aeron build also compiles the
# archive API (Gradle) and requires CMake 3.26, so populate that tag and
# build only the embedded C media driver. aeron_driver_static compiles the
# C client into the same archive.
FetchContent_Declare(
	aeron
	GIT_REPOSITORY https://github.com/real-logic/aeron.git
	GIT_TAG 1.46.7
	GIT_SHALLOW TRUE
)
FetchContent_GetProperties(aeron)
if(NOT aeron_POPULATED)
	FetchContent_Populate(aeron)
endif()

if(NOT EXISTS "${aeron_SOURCE_DIR}/aeron-driver/src/main/c/CMakeLists.txt")
	message(FATAL_ERROR "Aeron 1.46.7 media driver sources were not fetched from tag 1.46.7")
endif()

set(AERON_SRC "${aeron_SOURCE_DIR}")
include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/patch-aeron-src.cmake")

set(AERON_C_CLIENT_SOURCE_PATH "${aeron_SOURCE_DIR}/aeron-client/src/main/c")
find_package(Threads REQUIRED)
add_subdirectory(
	"${aeron_SOURCE_DIR}/aeron-driver/src/main/c"
	"${aeron_BINARY_DIR}/driver"
	EXCLUDE_FROM_ALL)

if(NOT TARGET aeron_driver_static)
	message(FATAL_ERROR "Aeron static media driver target aeron_driver_static was not created")
endif()

set_target_properties(aeron_driver_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(MSVC)
	# Keep the embedded driver on the same static CRT as the plugin (/MT).
	set_property(TARGET aeron_driver_static PROPERTY
		MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
	target_compile_options(aeron_driver_static PRIVATE
		$<$<CONFIG:Debug>:/MTd>
		$<$<NOT:$<CONFIG:Debug>>:/MT>
		/UUNICODE
		/U_UNICODE)
endif()
target_compile_definitions(aeron_driver_static PRIVATE
	"AERON_VERSION_TXT=\"1.46.7\""
	AERON_VERSION_MAJOR=1
	AERON_VERSION_MINOR=46
	AERON_VERSION_PATCH=7
	"AERON_VERSION_GITSHA=\"1.46.7\""
	_FILE_OFFSET_BITS=64
)
if(MSVC)
	# WIN32 is already predefined by MSVC. NOMINMAX and the CRT macros must
	# not leak onto macOS, where the same driver target is compiled.
	target_compile_definitions(aeron_driver_static PRIVATE
		NOMINMAX
		WIN32
		_CRT_SECURE_NO_WARNINGS
		_CRT_NONSTDC_NO_WARNINGS
		_ENABLE_EXTENDED_ALIGNED_STORAGE)
endif()

target_link_libraries(${target_name} PRIVATE aeron_driver_static nlohmann_json::nlohmann_json)

if(WIN32)
	target_link_libraries(${target_name} PRIVATE ws2_32 wsock32 iphlpapi)
endif()
if(CMAKE_THREAD_LIBS_INIT)
	target_link_libraries(${target_name} PRIVATE ${CMAKE_THREAD_LIBS_INIT})
endif()
if(CMAKE_DL_LIBS)
	target_link_libraries(${target_name} PRIVATE ${CMAKE_DL_LIBS})
endif()
