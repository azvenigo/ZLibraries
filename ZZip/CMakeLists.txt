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
   ${ZLIBRARIES_ROOT}/zhelpers/Crc32Fast.h      
   ${ZLIBRARIES_ROOT}/zhelpers/Crc32Fast.cpp
   ${ZLIBRARIES_ROOT}/zhelpers/HTTPCache.h      
   ${ZLIBRARIES_ROOT}/zhelpers/HTTPCache.cpp
   ${ZLIBRARIES_ROOT}/zhelpers/ThreadPool.h
)

common_use_curl()

list(APPEND COMMON_INCLUDE_DIRS
   ${ZLIBRARIES_ROOT}/external/zlib
)



set(ZLIB_SOURCES
   ${ZLIBRARIES_ROOT}/external/zlib/deflate.c 
   ${ZLIBRARIES_ROOT}/external/zlib/inflate.c 
   ${ZLIBRARIES_ROOT}/external/zlib/adler32.c 
   ${ZLIBRARIES_ROOT}/external/zlib/zutil.c 
   ${ZLIBRARIES_ROOT}/external/zlib/crc32.c 
   ${ZLIBRARIES_ROOT}/external/zlib/trees.c 
   ${ZLIBRARIES_ROOT}/external/zlib/inftrees.c 
   ${ZLIBRARIES_ROOT}/external/zlib/inffast.c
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

