cmake_minimum_required(VERSION 3.20)
project(mini_exchange CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
add_compile_options(-Wall -Wextra -Wshadow)

# cmake -DSAN=address,undefined finds memory errors. -DSAN=thread finds races.
set(SAN "" CACHE STRING "Sanitizers to use")
if(SAN)
  add_compile_options(-fsanitize=${SAN} -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=${SAN})
endif()

find_package(Threads REQUIRED)

# Linux normally uses epoll. This tests the version that a Mac uses.
option(USE_POLL "Use poll instead of epoll" OFF)
if(USE_POLL)
  add_compile_definitions(USE_POLL)
endif()

add_library(engine engine/engine.cpp engine/state.cpp)
add_library(storage storage/disk.cpp storage/store.cpp)
target_link_libraries(storage engine Threads::Threads)

add_library(raft raft/raft.cpp raft/node.cpp)
target_link_libraries(raft storage)

add_library(net server/message.cpp server/net.cpp server/group.cpp server/links.cpp server/accounts.cpp server/server.cpp client/client.cpp)
target_link_libraries(net raft)

add_executable(server server/main.cpp)
target_link_libraries(server net)
add_executable(client client/main.cpp)
target_link_libraries(client net)
add_executable(load client/load.cpp)
target_link_libraries(load net)
add_executable(crash_test tools/crash_test.cpp)
target_link_libraries(crash_test net)
add_executable(group_test tools/group_test.cpp)
target_link_libraries(group_test net)
add_executable(make_accounts tools/make_accounts.cpp)

add_executable(bench_engine tools/bench_engine.cpp)
target_link_libraries(bench_engine engine)
add_executable(bench_fsync tools/bench_fsync.cpp)

include(FetchContent)
FetchContent_Declare(googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.15.2)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

enable_testing()
add_executable(tests tests/test_engine.cpp tests/test_random.cpp tests/test_server.cpp tests/test_store.cpp tests/test_raft.cpp tests/test_group.cpp)
target_link_libraries(tests net gtest_main Threads::Threads)
include(GoogleTest)
gtest_discover_tests(tests)
