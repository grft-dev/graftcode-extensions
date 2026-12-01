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
