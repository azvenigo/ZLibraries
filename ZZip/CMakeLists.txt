cmake_minimum_required(VERSION 3.29.0)

project(ZZip)
set_property(DIRECTORY ${CMAKE_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ZZip)

include(${CMAKE_CURRENT_LIST_DIR}/../CMakeLists_Common.txt)

add_compile_definitions(
    ENABLE_HTTP
)

#################################################################################
# ZZip

set(ZZIP_SOURCE
	main.cpp 
	ZZipAPI.h ZZipAPI.cpp 
	ZipJob.h ZipJob.cpp 
	ZipHeaders.h ZipHeaders.cpp 
	ZZipTrackers.h 
	ZZipHelpers.h
	zlibAPI.h zlibAPI.cpp
	)


#################################################################################
# Mods for this project

list(APPEND COMMON_SOURCE 
   ${COMMON_PATH}/zhelpers/Crc32Fast.h      
   ${COMMON_PATH}/zhelpers/Crc32Fast.cpp
   ${COMMON_PATH}/zhelpers/HTTPCache.h      
   ${COMMON_PATH}/zhelpers/HTTPCache.cpp
   ${COMMON_PATH}/zhelpers/ThreadPool.h
)

common_use_curl()

list(APPEND COMMON_INCLUDE_DIRS
   ${COMMON_PATH}/zlib
)



set(ZLIB_SOURCES
   ${COMMON_PATH}/zlib/deflate.c 
   ${COMMON_PATH}/zlib/inflate.c 
   ${COMMON_PATH}/zlib/adler32.c 
   ${COMMON_PATH}/zlib/zutil.c 
   ${COMMON_PATH}/zlib/crc32.c 
   ${COMMON_PATH}/zlib/trees.c 
   ${COMMON_PATH}/zlib/inftrees.c 
   ${COMMON_PATH}/zlib/inffast.c
)

set_source_files_properties(${ZLIB_SOURCES} PROPERTIES COMPILE_OPTIONS "/w")

    add_compile_options(
       /wd4242  # zlib type conversion
       /wd4131  # zlib using old style declarator
    )

#################################################################################
# GUI groups

source_group(Common FILES ${COMMON_SOURCE})
source_group(ZZip FILES ${ZZIP_SOURCE})

set_source_files_properties(ZZip PROPERTIES COMPILE_OPTIONS "/w")


#################################################################################
# BUILD

include_directories(${COMMON_INCLUDE_DIRS})
link_directories(${COMMON_LINK_DIRS})
add_executable(ZZip ${ZZIP_SOURCE} ${COMMON_SOURCE} ${ZLIB_SOURCES} )
target_link_libraries(ZZip ${COMMON_LIBS})

