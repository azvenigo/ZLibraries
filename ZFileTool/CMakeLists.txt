cmake_minimum_required(VERSION 3.29.0)

project(ZFileTool)
set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ZFileTool)

include(${CMAKE_CURRENT_LIST_DIR}/../CMakeLists_Common.txt)

add_compile_definitions(
    ENABLE_UPDATE_CHECK
)

#################################################################################
# ZFileTool

set(ZFILETOOL_SOURCE
   main.cpp
   Commands.h           Commands.cpp
   ByteOps.h            ByteOps.cpp
   CDC.h
   cmd_gen.cpp
   cmd_stitch.cpp
   cmd_bytes.cpp
   cmd_diff.cpp
   cmd_cdc.cpp
   cmd_usage.cpp
)

#################################################################################
# Mods for this project

list(APPEND COMMON_SOURCE
   ${ZLIBRARIES_ROOT}/zhelpers/Crc32Fast.h
   ${ZLIBRARIES_ROOT}/zhelpers/Crc32Fast.cpp
   ${ZLIBRARIES_ROOT}/zhelpers/cdc/fastcdc.h
   ${ZLIBRARIES_ROOT}/zhelpers/cdc/fastcdc.cpp
)


#################################################################################
# GUI groups

source_group(Common FILES ${COMMON_SOURCE})
source_group(ZFileTool FILES ${ZFILETOOL_SOURCE})



#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(ZFileTool ${ZFILETOOL_SOURCE} ${COMMON_SOURCE})
target_link_libraries(ZFileTool ${COMMON_LIBS})
common_app_version(ZFileTool zfiletool www.azvenigo.com)
