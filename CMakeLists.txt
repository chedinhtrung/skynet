cmake_minimum_required(VERSION 3.16)
project(skynet)

file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp")
file(GLOB HEADERS "include/*.h") 

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)
add_library(skynet STATIC ${SOURCES})

# Test scripts
add_executable(test_getip ${SOURCES} "test/get_ip.cpp")
add_executable(test_listen ${SOURCES} "test/test_receiver.cpp")

