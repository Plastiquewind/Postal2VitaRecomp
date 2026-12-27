cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(NOT DEFINED ENV{VITASDK})
    message(FATAL_ERROR "Set VITASDK to the VitaSDK folder")
  endif()
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
endif()

project(portprobe C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "Vita Port Probe")
set(VITA_TITLEID "PRTP00001")
set(VITA_VERSION "01.00")
# ATTRIBUTE2=12 asks for the largest memory budget a game can have.
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")

add_executable(portprobe main.c)
target_compile_options(portprobe PRIVATE -O2 -Wall -Wextra -mcpu=cortex-a9 -mfpu=neon)
target_link_libraries(portprobe
  vitaGL vitashark SceShaccCgExt mathneon kubridge_stub_weak taihen_stub SceShaccCg_stub
  SceGxm_stub SceDisplay_stub SceCtrl_stub SceCommonDialog_stub SceAppMgr_stub SceKernelDmacMgr_stub
  ScePower_stub SceSysmodule_stub stdc++ m)

vita_create_self(eboot.bin portprobe UNSAFE)
vita_create_vpk(portprobe.vpk ${VITA_TITLEID} eboot.bin VERSION ${VITA_VERSION} NAME ${VITA_APP_NAME})
