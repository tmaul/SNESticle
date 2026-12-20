#
# Portable build of SNGEXticle (Linux, macOS, Windows; x86, x86-64, ARM, ...)
#
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
#
# Targets:
#   snescore     static library with the emulator core
#   snheadless   command-line runner for testing and benchmarking (no dependencies)
#   sngexticle    SDL2 frontend (built when SDL2 is found)
#   sngexticle_psp  PSP EBOOT.PBP (when configured with psp-cmake from pspdev)
#
# The Visual Studio project in SNGEXticle/Project/win32 remains the native
# Windows (DirectX) build.
#

cmake_minimum_required(VERSION 3.10)
project(SNGEXticle C CXX)

option(SNGEXTICLE_SDL "Build the SDL2 frontend if SDL2 is available" ON)
option(SNGEXTICLE_NATIVE "Optimise for the build machine's CPU (-march=native)" OFF)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# the core assumes a little-endian cpu (as are x86, ARM and RISC-V in practice)
include(TestBigEndian)
test_big_endian(SNGEXTICLE_BIG_ENDIAN)
if(SNGEXTICLE_BIG_ENDIAN)
	message(FATAL_ERROR "SNGEXticle requires a little-endian target")
endif()

set(GEP ${CMAKE_CURRENT_SOURCE_DIR}/Gep)
set(SNS ${CMAKE_CURRENT_SOURCE_DIR}/SNGEXticle/Source)

file(GLOB SNESCORE_SOURCES
	${SNS}/common/*.c
	${SNS}/common/*.cpp
)

list(APPEND SNESCORE_SOURCES
	${SNS}/win32/snmask.cpp
	${GEP}/Source/portable/console.c
	${GEP}/Source/common/dataio.cpp
	${GEP}/Source/common/emurom.cpp
	${GEP}/Source/common/emusys.cpp
	${GEP}/Source/common/memspace.cpp
	${GEP}/Source/common/mixbuffer.cpp
	${GEP}/Source/common/mixconvert.cpp
	${GEP}/Source/common/pixelformat.cpp
	${GEP}/Source/common/surface.cpp
	${GEP}/Source/win32/rendersurface.cpp
)

add_library(snescore STATIC ${SNESCORE_SOURCES})

# the portable headers must come first: SNGEXticle/Source/win32 has its own types.h
target_include_directories(snescore PUBLIC
	${GEP}/Include/portable
	${GEP}/Include/common
	${SNS}/portable
	${SNS}/common
	${GEP}/Source/common
)

target_compile_definitions(snescore PUBLIC
	CODE_PLATFORM=5
	CODE_DEBUG=0
	PROF_ENABLED=0
)

if(MSVC)
	target_compile_definitions(snescore PUBLIC _CRT_SECURE_NO_WARNINGS)
	target_compile_options(snescore PRIVATE /W3)
else()
	target_compile_options(snescore PRIVATE -Wall -Wno-unused -Wno-misleading-indentation
		$<$<COMPILE_LANGUAGE:CXX>:-Wno-write-strings>)
	if(SNGEXTICLE_NATIVE)
		target_compile_options(snescore PUBLIC -march=native)
	endif()
endif()

find_library(MATH_LIBRARY m)
if(MATH_LIBRARY)
	target_link_libraries(snescore PUBLIC ${MATH_LIBRARY})
endif()

if(PSP)
	# PSP homebrew (pspdev toolchain):
	#   psp-cmake -S . -B build-psp && cmake --build build-psp
	# produces build-psp/EBOOT.PBP
	add_executable(sngexticle_psp
		${SNS}/psp/pspmain.cpp
		${SNS}/psp/pspvideo.cpp
		${SNS}/psp/pspsound.cpp
		${SNS}/psp/pspme.cpp
	)
	target_link_libraries(sngexticle_psp PRIVATE snescore
		pspdebug pspgu pspge pspdisplay pspaudio pspctrl psppower psprtc)
	target_compile_options(sngexticle_psp PRIVATE -Wall -Wno-unused -Wno-write-strings)

	# Sound mixing and colour math on the Media Engine need mcidclan's
	# libmecore (MIT): https://github.com/mcidclan/psp-media-engine-custom-core
	# Without it both run on the main CPU.
	find_library(MECORE_LIB me-core)
	find_path(MECORE_INCLUDE me-core-mapper/me-core.h)
	if(MECORE_LIB AND MECORE_INCLUDE)
		message(STATUS "libmecore found: sound mixing and colour math can run on the Media Engine")
		target_compile_definitions(sngexticle_psp PRIVATE PSP_HAVE_MECORE=1)
		target_link_libraries(sngexticle_psp PRIVATE ${MECORE_LIB})
	else()
		message(STATUS "libmecore not found: sound mixing and colour math run on the main CPU")
	endif()

	create_pbp_file(
		TARGET sngexticle_psp
		TITLE "SNGEXticle"
		BUILD_PRX
	)
	return()
endif()

add_executable(snheadless ${SNS}/portable/snheadless.cpp)
target_link_libraries(snheadless PRIVATE snescore)

if(SNGEXTICLE_SDL)
	find_package(SDL2 QUIET)
	if(SDL2_FOUND)
		add_executable(sngexticle ${SNS}/portable/sdlmain.cpp)
		if(TARGET SDL2::SDL2)
			if(TARGET SDL2::SDL2main)
				target_link_libraries(sngexticle PRIVATE SDL2::SDL2main)
			endif()
			target_link_libraries(sngexticle PRIVATE snescore SDL2::SDL2)
		else()
			# older SDL2 config files only set variables
			target_include_directories(sngexticle PRIVATE ${SDL2_INCLUDE_DIRS})
			target_link_libraries(sngexticle PRIVATE snescore ${SDL2_LIBRARIES})
		endif()
	else()
		message(STATUS "SDL2 not found: building without the sngexticle frontend")
	endif()
endif()
