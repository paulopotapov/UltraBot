cmake_minimum_required(VERSION 3.28)
project(ubos_edge_agent LANGUAGES CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Use the system's libraries and generators only. PATH may lead to others, for
# example conda's newer protoc, which do not match.
set(CMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH OFF)

include(${CMAKE_CURRENT_LIST_DIR}/../process-supervisor/cmake/flags.cmake)
if(UBOS_BUILD_TESTS)
  enable_testing()
endif()
add_subdirectory(../process-supervisor process-supervisor)

find_program(PROTOC protoc REQUIRED)
find_program(GRPC_PLUGIN grpc_cpp_plugin REQUIRED)
find_package(PkgConfig REQUIRED)
find_package(Protobuf REQUIRED)
find_package(OpenSSL 3 REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(LibArchive REQUIRED)
find_package(nlohmann_json REQUIRED)
pkg_check_modules(GRPC REQUIRED IMPORTED_TARGET grpc++)

# Generated code: compiled without our warnings, included as a system header.
set(PROTO_DIR ${CMAKE_CURRENT_LIST_DIR}/../communication/proto/ultrabotos/v1)
set(GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR})
add_custom_command(
  OUTPUT ${GEN_DIR}/fleet.pb.cc ${GEN_DIR}/fleet.pb.h
         ${GEN_DIR}/fleet.grpc.pb.cc ${GEN_DIR}/fleet.grpc.pb.h
  COMMAND ${PROTOC} --proto_path=${PROTO_DIR} --cpp_out=${GEN_DIR}
          --grpc_out=${GEN_DIR} --plugin=protoc-gen-grpc=${GRPC_PLUGIN} fleet.proto
  DEPENDS ${PROTO_DIR}/fleet.proto
  VERBATIM)
function(ubos_generated_library name)
  add_library(${name} STATIC ${ARGN})
  target_compile_features(${name} PUBLIC cxx_std_20)
  target_include_directories(${name} SYSTEM PUBLIC ${GEN_DIR})
  if(UBOS_SANITIZE)
    target_compile_options(${name} PRIVATE -fsanitize=${UBOS_SANITIZE})
  endif()
endfunction()
ubos_generated_library(fleet_messages ${GEN_DIR}/fleet.pb.cc ${GEN_DIR}/fleet.pb.h)
target_link_libraries(fleet_messages PUBLIC protobuf::libprotobuf)
ubos_generated_library(fleet_grpc ${GEN_DIR}/fleet.grpc.pb.cc ${GEN_DIR}/fleet.grpc.pb.h)
target_link_libraries(fleet_grpc PUBLIC fleet_messages PkgConfig::GRPC)

# Everything that works without a network connection.
add_library(ubos_agent_core STATIC
  src/archive.cpp
  src/commands.cpp
  src/config.cpp
  src/control_socket.cpp
  src/crypto.cpp
  src/deployment.cpp
  src/event_outbox.cpp
  src/faults.cpp
  src/fsutil.cpp
  src/json_log.cpp
  src/manifest.cpp
  src/metrics.cpp
  src/privileges.cpp
  src/release_store.cpp
  src/sensor_monitor.cpp
  src/store.cpp)
target_include_directories(ubos_agent_core PUBLIC src)
target_link_libraries(ubos_agent_core PUBLIC ubos_supervisor fleet_messages
  nlohmann_json::nlohmann_json PRIVATE OpenSSL::Crypto SQLite::SQLite3 LibArchive::LibArchive)

add_library(ubos_agent_net STATIC src/agent.cpp src/identity.cpp src/session.cpp)
target_link_libraries(ubos_agent_net PUBLIC ubos_agent_core fleet_grpc)

add_executable(ubos-agent src/main.cpp)
target_link_libraries(ubos-agent PRIVATE ubos_agent_net)
add_executable(ubos-netfault src/netfault_main.cpp src/netem.cpp)
target_link_libraries(ubos-netfault PRIVATE ubos_flags)
target_include_directories(ubos-netfault PRIVATE ../process-supervisor/include)
add_executable(ubos-stress src/stress_main.cpp)
target_link_libraries(ubos-stress PRIVATE ubos_flags Threads::Threads)

install(TARGETS ubos-agent ubos-netfault ubos-stress RUNTIME DESTINATION bin)

if(UBOS_BUILD_TESTS)
  add_subdirectory(tests)
endif()
