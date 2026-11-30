# ecat_rt_demo - real-time EtherCAT control loop demo for QNX OS 8.0.
# Build against an installed SOEM (with the QNX port):
#   cmake -S apps/ecat_rt_demo -B build/demo -Dsoem_DIR=<soem-install>/cmake
cmake_minimum_required(VERSION 3.16)
project(ecat_rt_demo LANGUAGES C)

find_package(soem CONFIG REQUIRED)

add_executable(ecat_rt_demo ecat_rt_demo.c)
target_link_libraries(ecat_rt_demo PRIVATE soem)
target_compile_options(ecat_rt_demo PRIVATE -Wall -Wextra)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "QNX")
  # libm is part of libc on QNX
  target_link_libraries(ecat_rt_demo PRIVATE m)
endif()
install(TARGETS ecat_rt_demo DESTINATION bin)
