cmake_minimum_required(VERSION 3.29.0)

project(ZNetTool)

include(${CMAKE_CURRENT_LIST_DIR}/../CMakeLists_Common.txt)
common_use_curl()

add_compile_definitions(
    ENABLE_UPDATE_CHECK
)

#################################################################################
# ZNetTool

set(ZNETTOOL_SOURCE
   main.cpp
   SpeedTest.h          SpeedTest.cpp
)


#################################################################################
# GUI groups

source_group(Common FILES ${COMMON_SOURCE})
source_group(ZNetTool FILES ${ZNETTOOL_SOURCE})



#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(ZNetTool ${ZNETTOOL_SOURCE} ${COMMON_SOURCE})
target_link_libraries(ZNetTool ${COMMON_LIBS})
common_app_version(ZNetTool znettool www.azvenigo.com)
