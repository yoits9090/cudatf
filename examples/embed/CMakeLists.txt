cmake_minimum_required(VERSION 3.24)
project(cudatf_example LANGUAGES C)

find_package(cudatf 0.1 CONFIG REQUIRED)
add_executable(branch branch.c)
target_compile_features(branch PRIVATE c_std_11)
target_link_libraries(branch PRIVATE cudatf::engine)
