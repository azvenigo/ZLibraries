cmake_minimum_required(VERSION 3.29.0)

project(ZHelpersTest)
if(PROJECT_IS_TOP_LEVEL)    # in the combined solution, leave the startup project to the apps
    set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ZHelpersTest)
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../../CMakeLists_Common.txt)

option(ZCLI_STREAM_ONLY "Test the stream-only CLI backend" OFF)
if(ZCLI_STREAM_ONLY)
    remove_definitions(-DENABLE_CLE -DENABLE_COMMAND_HISTORY)
endif()


#################################################################################
# ZHelpersTest

set(ZHELPERS_TEST_SOURCE
   main.cpp
)


#################################################################################
# GUI groups
source_group(Common FILES ${COMMON_SOURCE})
source_group(ZHelpersTest FILES ${ZHELPERS_TEST_SOURCE})


#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(ZHelpersTest ${ZHELPERS_TEST_SOURCE} ${COMMON_SOURCE})
target_link_libraries(ZHelpersTest ${COMMON_LIBS})

if(ZCLI_STREAM_ONLY)
    target_compile_definitions(ZHelpersTest PRIVATE ZCLI_STREAM_ONLY=1)
endif()
