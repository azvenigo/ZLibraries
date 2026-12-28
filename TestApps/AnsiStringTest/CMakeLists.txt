cmake_minimum_required(VERSION 3.29.0)

project(AnsiStringTest)
if(PROJECT_IS_TOP_LEVEL)    # in the combined solution, leave the startup project to the apps
    set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT AnsiStringTest)
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../../CMakeLists_Common.txt)


#################################################################################
# AnsiStringTest

set(ANSI_STRING_TEST_SOURCE 
   main.cpp
)


#################################################################################
# GUI groups
source_group(Common FILES ${COMMON_SOURCE})
source_group(AnsiStringTest FILES ${ANSI_STRING_TEST_SOURCE})


#################################################################################
# Mods for this project

remove_definitions(-DENABLE_CLM -DENABLE_CLE -DUNICODE -D_UNICODE)


#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(AnsiStringTest ${ANSI_STRING_TEST_SOURCE} ${COMMON_SOURCE})
target_link_libraries(AnsiStringTest ${COMMON_LIBS})
    