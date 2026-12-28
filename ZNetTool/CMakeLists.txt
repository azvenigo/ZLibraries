cmake_minimum_required(VERSION 3.29.0)

project(ZNetTool)

include(${CMAKE_CURRENT_LIST_DIR}/../CMakeLists_Common.txt)
common_use_curl()

add_compile_definitions(
    ENABLE_UPDATE_CHECK
    ENABLE_HTTP
)

#################################################################################
# ZNetTool

set(ZNETTOOL_SOURCE
   main.cpp
   SpeedTest.h          SpeedTest.cpp
   HTTPBench.h          HTTPBench.cpp
   Bench.h              Bench.cpp
   MiniHTTPServer.h     MiniHTTPServer.cpp
)


#################################################################################
# Mods for this project: ZFileHTTP needs HTTPCache

list(APPEND COMMON_SOURCE
   ${ZLIBRARIES_ROOT}/zhelpers/HTTPCache.h      ${ZLIBRARIES_ROOT}/zhelpers/HTTPCache.cpp
   ${ZLIBRARIES_ROOT}/zhelpers/ThreadPool.h
)

if(WIN32)
    list(APPEND COMMON_LIBS
       ws2_32.lib
    )
endif()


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
