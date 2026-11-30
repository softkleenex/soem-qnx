# SOEM platform file for QNX OS 8.0 (io-sock).
#
# Selected automatically when cross-compiling with the QNX toolchain
# (CMAKE_SYSTEM_NAME == QNX). It can also be selected on a Linux/macOS host
# with -DSOEM_PLATFORM=QNX to build the very same port sources for host-side
# testing against the virtual EtherCAT segment (sim/ecatsim.py).
#
# Part of soem-qnx (https://github.com/softkleenex/soem-qnx). GPLv3.

target_sources(soem PRIVATE
  osal/qnx/osal.c
  osal/qnx/osal_defs.h
  oshw/qnx/oshw.c
  oshw/qnx/oshw.h
  oshw/qnx/nicdrv.c
  oshw/qnx/nicdrv.h
)

target_include_directories(soem PUBLIC
  $<BUILD_INTERFACE:${SOEM_SOURCE_DIR}/osal/qnx>
  $<BUILD_INTERFACE:${SOEM_SOURCE_DIR}/oshw/qnx>
  $<INSTALL_INTERFACE:include/soem>
)

foreach(target IN ITEMS
    soem
    ec_sample
    eepromtool
    eni_test
    eoe_test
    firm_update
    simple_ng
    slaveinfo)
  if (TARGET ${target})
    target_compile_options(${target} PRIVATE
      -Wall
      -Wextra
    )
  endif()
endforeach()

if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  # QNX: POSIX extensions + BSD socket/BPF API. pthreads and clock_* live in
  # libc; the socket API (socket, ioctl on BPF, if_nameindex) is in libsocket.
  target_compile_definitions(soem PUBLIC _QNX_SOURCE)
  target_link_libraries(soem PUBLIC socket)
  # Some SDP layouts keep the io-sock (FreeBSD) networking headers, including
  # <net/bpf.h>, in a separate directory. Use it when present.
  if(DEFINED ENV{QNX_TARGET} AND EXISTS "$ENV{QNX_TARGET}/usr/include/io-sock/net/bpf.h")
    target_include_directories(soem PRIVATE "$ENV{QNX_TARGET}/usr/include/io-sock")
  endif()
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_compile_definitions(soem PUBLIC _GNU_SOURCE)
  target_link_libraries(soem PUBLIC pthread rt)
else()
  # macOS / BSD host build used for tests
  target_link_libraries(soem PUBLIC pthread)
endif()

install(FILES
  osal/qnx/osal_defs.h
  oshw/qnx/nicdrv.h
  DESTINATION include/soem
)
