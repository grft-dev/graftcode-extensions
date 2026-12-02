include(FetchContent)

FetchContent_Declare(json
    GIT_REPOSITORY https://github.com/nlohmann/json
    GIT_TAG v3.12.0
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(json)

set(HEADERS
    "TransportWire.h"
    "WireClient.h"
    "WireServer.h"
    "WireNet.h"
)

set(SOURCES
    "TransportWire.cpp"
    "WireClient.cpp"
    "WireServer.cpp"
    "WireNet.cpp"
)

add_library(WirePlugin SHARED ${SOURCES} ${HEADERS})
target_include_directories(WirePlugin PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../GraftcodePluginsInterfaces"
)
target_link_libraries(WirePlugin PRIVATE nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(WirePlugin PRIVATE ws2_32)
endif()
set_target_properties(WirePlugin PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
if(MSVC)
    set_property(TARGET WirePlugin PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
