cmake_minimum_required(VERSION 3.25)

project(
	SimpleFootprints
	VERSION 0.19.1
	LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)

# One DLL for SE 1.5.97 and AE 1.6.x / 1.7.x through Address Library. VR not supported.
set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)

add_subdirectory(extern/CommonLibSSE-NG CommonLibSSE EXCLUDE_FROM_ALL)
include(extern/CommonLibSSE-NG/cmake/CommonLibSSE.cmake)

add_commonlibsse_plugin(
	${PROJECT_NAME}
	USE_ADDRESS_LIBRARY
	SOURCES
		src/main.cpp
		src/Creatures.cpp
		src/Creatures.h
		src/Footprints.cpp
		src/Footprints.h
		src/Particles.cpp
		src/Particles.h
		src/PuffData.h
		src/Settings.cpp
		src/Settings.h
		src/UI.cpp
		src/UI.h
)

target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)
target_include_directories(${PROJECT_NAME} PRIVATE src extern/SKSEMenuFramework)
target_compile_definitions(${PROJECT_NAME} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
