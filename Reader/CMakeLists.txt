cmake_minimum_required(VERSION 3.29.0)

project(Reader)
set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT Reader)

include(${CMAKE_CURRENT_LIST_DIR}/../CMakeLists_Common.txt)

add_compile_definitions(
    ENABLE_UPDATE_CHECK
)


#################################################################################
# Reader

set(READER_SOURCE
   ReaderWin.h 	ReaderWin.cpp
   BinarySelection.h
   BinaryWin.h 	BinaryWin.cpp
   DiffWin.h 	DiffWin.cpp
   main.cpp
)

list(APPEND COMMON_SOURCE
   ${ZLIBRARIES_ROOT}/zhelpers/cdc/fastcdc.h
   ${ZLIBRARIES_ROOT}/zhelpers/cdc/fastcdc.cpp
)


#################################################################################
# GUI groups

source_group(Common FILES ${COMMON_SOURCE})
source_group(Reader FILES ${READER_SOURCE})


#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(Reader ${READER_SOURCE} ${COMMON_SOURCE})
target_link_libraries(Reader ${COMMON_LIBS})
common_app_version(Reader reader www.azvenigo.com)
