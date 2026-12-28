cmake_minimum_required(VERSION 3.29.0)

project(VS_Launcher)

include(${CMAKE_CURRENT_LIST_DIR}/../../CMakeLists_Common.txt)

#################################################################################
# VS_Launcher

set(VS_LAUNCHER_SOURCE 
   main.cpp
)


#################################################################################
# GUI groups

source_group(Common FILES ${COMMON_SOURCE} )
source_group(VS_Launcher FILES ${VS_LAUNCHER_SOURCE})

#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(VS_Launcher ${VS_LAUNCHER_SOURCE} ${COMMON_SOURCE})
target_link_libraries(VS_Launcher ${COMMON_LIBS})
    