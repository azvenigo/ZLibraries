cmake_minimum_required(VERSION 3.29.0)

project(HTTPBench)
set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT HTTPBench)

include(${CMAKE_CURRENT_LIST_DIR}/../CMakeLists_Common.txt)

add_compile_definitions(
    ENABLE_HTTP
)

# Builds this tool against a ZFileHTTP that has no ReadWholeFile or pool configuration, to compare
# the two. The whole-file strategy then compiles to a stub that always fails, so only
# "-strategy:split" is meaningful (see Bench.cpp).
option(HTTPBENCH_BASELINE "Build against a pre-fix ZFileHTTP (split strategy only)" OFF)
if(HTTPBENCH_BASELINE)
    add_compile_definitions(HTTPBENCH_BASELINE)
endif()

#################################################################################
# HTTPBench: benchmarks and checks for ZFileHTTP/ZFileHTTPSession (see main.cpp)

set(HTTPBENCH_SOURCE
    main.cpp
    MiniHTTPServer.h   MiniHTTPServer.cpp
    Bench.h            Bench.cpp
)

#################################################################################
# Mods for this project: ZFileHTTP (in COMMON_SOURCE, but only active under ENABLE_HTTP) needs
# HTTPCache and curl; the client side needs ThreadPool.

list(APPEND COMMON_SOURCE
   ${COMMON_PATH}/zhelpers/HTTPCache.h      ${COMMON_PATH}/zhelpers/HTTPCache.cpp
   ${COMMON_PATH}/zhelpers/ThreadPool.h
)

common_use_curl()

if(WIN32)
    list(APPEND COMMON_LIBS
       ws2_32.lib
    )
endif()

#################################################################################
# GUI groups

source_group(Common FILES ${COMMON_SOURCE})
source_group(HTTPBench FILES ${HTTPBENCH_SOURCE})

#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(HTTPBench ${HTTPBENCH_SOURCE} ${COMMON_SOURCE})
target_link_libraries(HTTPBench ${COMMON_LIBS})

