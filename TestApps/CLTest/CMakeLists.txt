cmake_minimum_required(VERSION 3.29.0)

project(CLTest)

include(${CMAKE_CURRENT_LIST_DIR}/../../CMakeLists_Common.txt)

add_compile_definitions(
    ENABLE_TALLY
)

#################################################################################
# CLTest

set(CL_SOURCE 
   main.cpp
)

#################################################################################
# GUI groups

source_group(Common FILES ${COMMON_SOURCE} )
source_group(CLTest FILES ${CL_SOURCE})

#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(CLTest ${CL_SOURCE} ${COMMON_SOURCE})
target_link_libraries(CLTest ${COMMON_LIBS})
    