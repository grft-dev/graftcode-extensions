set(target_name ActivemqPlugin)

add_library(${target_name} SHARED
        "TransportActivemq.cpp"
        "ActivemqClient.cpp"
        "ActivemqServer.cpp"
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

target_link_libraries(${target_name} PUBLIC nlohmann_json::nlohmann_json)

if(WIN32)
    target_link_libraries(${target_name} PUBLIC ws2_32)
endif()
