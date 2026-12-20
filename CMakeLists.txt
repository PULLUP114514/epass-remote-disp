cmake_minimum_required(VERSION 3.18)
project(epass-remote-disp C)

# USB 模式会按编译时的安装路径再次启动接收器并加载驱动盘。
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(CMAKE_INSTALL_PREFIX "/usr" CACHE PATH "Install prefix" FORCE)
endif()
include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
pkg_check_modules(NETWORK REQUIRED IMPORTED_TARGET epnetwork epass-ime epass-app-common)
find_package(srgnvdec REQUIRED CONFIG)
get_target_property(cast_features srgnvdec::srgnvdec INTERFACE_COMPILE_DEFINITIONS)
if(NOT "SRGNVDEC_HAVE_H265=1" IN_LIST cast_features)
  message(FATAL_ERROR "epass-remote-disp requires HEVC support in srgnvdec")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS usb.sh)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/usb.sh" usb_script)
string(REPLACE "\\" "\\\\" usb_script "${usb_script}")
string(REPLACE "\"" "\\\"" usb_script "${usb_script}")
string(REPLACE "\n" "\\n\"\n  \"" usb_script "${usb_script}")
configure_file(transport_scripts.h.in transport_scripts.h @ONLY)

add_executable(epass-remote-disp receiver.c waiting.c controls.c hid.c)
target_compile_features(epass-remote-disp PRIVATE c_std_11)
target_compile_options(epass-remote-disp PRIVATE -Wall -Wextra)
target_include_directories(epass-remote-disp PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(epass-remote-disp PRIVATE PkgConfig::NETWORK srgnvdec::srgnvdec)
target_compile_definitions(epass-remote-disp PRIVATE
  CAST_BINARY="${CMAKE_INSTALL_FULL_BINDIR}/epass-remote-disp"
  CAST_DRIVER_IMAGE="${CMAKE_INSTALL_FULL_DATADIR}/epass-remote-disp/drivers.iso")
install(TARGETS epass-remote-disp RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

find_program(CAST_XORRISO xorriso REQUIRED NO_CMAKE_FIND_ROOT_PATH)
find_program(CAST_UPX NAMES upx upx-ucl REQUIRED NO_CMAKE_FIND_ROOT_PATH)
set(cast_host ${CMAKE_CURRENT_BINARY_DIR}/epass-cast)
add_custom_command(OUTPUT ${cast_host}
  COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/linux/build.sh ${cast_host}
  DEPENDS linux/build.sh linux/main.c linux/portal.c linux/cast.h linux/kde-mode.sh
  VERBATIM)
set(cast_windows ${CMAKE_CURRENT_BINARY_DIR}/windows-disk)
set(windows_inputs windows/build.sh windows/main.cpp windows/install.cpp windows/stream.cpp
    windows/usb.cpp windows/virtual.cpp windows/capture.cpp windows/capture.h windows/graphics_capture.cpp
    windows/graphics_capture.h windows/cast.h windows/tray.cpp windows/driver-files.txt)
add_custom_command(OUTPUT ${cast_windows}/epass-cast.exe ${cast_windows}/windows-source.tar.gz
  COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/windows/build.sh ${cast_windows} ${CAST_UPX}
  DEPENDS ${windows_inputs}
  VERBATIM)
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/drivers.iso
  COMMAND ${CAST_XORRISO} -as mkisofs -quiet -no-pad -R -J -V EPASS_DISPLAY -graft-points
    -o ${CMAKE_CURRENT_BINARY_DIR}/drivers.iso epass-cast=${cast_host}
    epass-cast.exe=${cast_windows}/epass-cast.exe README.md
  # CD-ROM LUN 至少需要 300 个 2048 字节扇区。
  COMMAND truncate -s ">1M" ${CMAKE_CURRENT_BINARY_DIR}/drivers.iso
  DEPENDS ${cast_host} ${cast_windows}/epass-cast.exe README.md CMakeLists.txt
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} VERBATIM)
add_custom_target(epass-remote-disp-disk ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/drivers.iso)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/drivers.iso DESTINATION ${CMAKE_INSTALL_DATADIR}/epass-remote-disp)
