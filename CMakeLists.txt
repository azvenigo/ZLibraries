cmake_minimum_required(VERSION 4.0.0)

# One solution with all of the projects

project(ZLibraries)

####################
# PROJECTS
add_subdirectory(ZFileTool)
add_subdirectory(Reader)
add_subdirectory(ZNetTool)

# Builds the Common code without UNICODE/_UNICODE, so a change that only compiles as wide
# strings breaks the build here rather than in some later non-Unicode app
add_subdirectory(AnsiStringTest)

# Windows-only projects
if(MSVC)
    add_subdirectory(ZZip)
    add_subdirectory(CLTest)
    add_subdirectory(HTTPBench)
endif()

################################################################################
