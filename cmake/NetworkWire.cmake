include_guard(GLOBAL)

find_package(flatbuffers CONFIG REQUIRED)

set(network_schema "${CMAKE_CURRENT_LIST_DIR}/../src/simulation/network_snapshot.fbs")
set(network_generated_dir "${CMAKE_BINARY_DIR}/generated")
set(network_generated_header "${network_generated_dir}/simulation/network_snapshot_generated.h")

# Generate accessors and builders with the same package that supplies the headers.
# Each build tree owns its generated file, including standalone simulator builds.
add_custom_command(
  OUTPUT "${network_generated_header}"
  COMMAND ${CMAKE_COMMAND} -E make_directory "${network_generated_dir}/simulation"
  COMMAND flatbuffers::flatc --cpp --cpp-std c++17 --scoped-enums
          -o "${network_generated_dir}/simulation" "${network_schema}"
  DEPENDS "${network_schema}" flatbuffers::flatc
  COMMENT "Generating the scenario network FlatBuffers contract"
  VERBATIM
)
add_custom_target(dtcity_network_schema DEPENDS "${network_generated_header}")

add_library(dtcity_network_wire INTERFACE)
target_link_libraries(dtcity_network_wire INTERFACE flatbuffers::flatbuffers)
target_include_directories(dtcity_network_wire INTERFACE "${network_generated_dir}")
add_dependencies(dtcity_network_wire dtcity_network_schema)
