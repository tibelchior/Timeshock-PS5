# Builds only the lifter (tools/recomp) so it works before generated/ exists.
cmake_minimum_required(VERSION 3.25)
project(FjLifter LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
include(FetchContent)
get_filename_component(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
set(CMAKE_SOURCE_DIR_SAVE ${CMAKE_SOURCE_DIR})
add_subdirectory(${ROOT}/tools/recomp ${CMAKE_BINARY_DIR}/tools/recomp)
