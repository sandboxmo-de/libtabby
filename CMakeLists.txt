# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# CMake build for libtabby, next to the Makefile. It builds one static library, `tabby`
# (alias tabby::tabby), and can be used through add_subdirectory() or installed and found
# with find_package(tabby).
#
#   cmake -B build-cmake && cmake --build build-cmake -j2 && ctest --test-dir build-cmake
#
# Wii (devkitPPC):
#
#   cmake -B build-wii -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Wii.cmake

cmake_minimum_required(VERSION 3.16)

project(tabby VERSION 0.2.0 LANGUAGES C)

if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
	set(TABBY_TOP_LEVEL ON)
else()
	set(TABBY_TOP_LEVEL OFF)
endif()

include(GNUInstallDirs)

if(TABBY_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# A path that's set on the command line or in the cache, or as a plain variable by a project that adds
# libtabby as a subdirectory. A plain variable has to be left alone: until policy CMP0126 (CMake 3.21),
# set(... CACHE ...) removes it when it makes the cache entry.
macro(tabby_path_setting name type doc)
	if(NOT DEFINED ${name} OR "${${name}}" STREQUAL "$CACHE{${name}}")
		set(${name} "" CACHE ${type} "${doc}")
	endif()
endmacro()

option(TABBY_AX "Build the Wii AX voice renderer" ON)
option(TABBY_DECODE "Build the decode-to-PCM call (tabby/decode.h)" ON)
option(TABBY_DECODE_WAV "Decode RIFF WAVE files" ON)
option(TABBY_DECODE_AU "Decode Sun/NeXT .au files" ON)
option(TABBY_DECODE_MP3 "Decode MP3 files (vendored minimp3)" ON)
option(TABBY_DECODE_VORBIS "Decode Ogg Vorbis files (vendored stb_vorbis)" ON)
option(TABBY_DECODE_FLAC "Decode FLAC files (vendored dr_flac)" ON)
option(TABBY_SFX "Build the sound-effects pool (tabby/sfx.h)" ON)
option(TABBY_STREAM "Build streams and the music player (tabby/stream.h); needs TABBY_DECODE and TABBY_SFX" ON)
option(TABBY_SONG "Build the song model and its importers (tabby/song.h)" ON)
option(TABBY_PLAYER "Build the players (tabby/player.h); needs TABBY_SONG" ON)
option(TABBY_CHECK_BORROWED "Debugging: notice borrowed sample points the host changed (borrow_changed in tabby/song.h)" OFF)
option(TABBY_BUILD_TOOLS "Build tabby-dump and tabby-play" ${TABBY_TOP_LEVEL})
tabby_path_setting(TABBY_CONFIG FILEPATH
	"Project header that sets the build masks (see include/tabby/config.h)")
option(TABBY_BUILD_TESTS "Build the tests and register them with CTest" ${TABBY_TOP_LEVEL})
option(TABBY_INSTALL "Add the install rules and the find_package(tabby) config" ${TABBY_TOP_LEVEL})

# ---------------------------------------------------------------------------------------------
# The library

set(TABBY_SOURCES src/version.c)

if(TABBY_AX)
	list(APPEND TABBY_SOURCES ports/wii/ax.c ports/wii/ax-coefs.c)
endif()

if(TABBY_SFX)
	list(APPEND TABBY_SOURCES src/sfx/sfx.c src/sfx/sfx-libc.c src/sfx/sfx-bass.c src/sfx/events.c)
endif()

# TABBY_DECODERS for this build, from the options. A project header given as TABBY_CONFIG can
# still set the mask itself, but only to readers the options built (decode.c checks this
# against TABBY_BUILD_DECODERS).
set(TABBY_DECODER_NAMES)
set(TABBY_DECODER_BITS 0)
if(TABBY_DECODE)
	list(APPEND TABBY_SOURCES src/decode/decode.c src/decode/decode-pcm.c src/decode/decode-src.c
		src/decode/decode-step.c
		src/decode/decode-libc.c)
	if(TABBY_DECODE_WAV)
		list(APPEND TABBY_SOURCES src/decode/decode-wav.c)
		list(APPEND TABBY_DECODER_NAMES TABBY_DEC_WAV)
		math(EXPR TABBY_DECODER_BITS "${TABBY_DECODER_BITS} | 1")
	endif()
	if(TABBY_DECODE_AU)
		list(APPEND TABBY_SOURCES src/decode/decode-au.c)
		list(APPEND TABBY_DECODER_NAMES TABBY_DEC_AU)
		math(EXPR TABBY_DECODER_BITS "${TABBY_DECODER_BITS} | 2")
	endif()
	if(TABBY_DECODE_MP3)
		list(APPEND TABBY_SOURCES src/decode/decode-mp3.c)
		list(APPEND TABBY_DECODER_NAMES TABBY_DEC_MP3)
		math(EXPR TABBY_DECODER_BITS "${TABBY_DECODER_BITS} | 4")
	endif()
	if(TABBY_DECODE_VORBIS)
		list(APPEND TABBY_SOURCES src/decode/decode-vorbis.c)
		list(APPEND TABBY_DECODER_NAMES TABBY_DEC_VORBIS)
		math(EXPR TABBY_DECODER_BITS "${TABBY_DECODER_BITS} | 8")
		set_source_files_properties(src/decode/decode-vorbis.c PROPERTIES
			COMPILE_OPTIONS "$<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wno-unused-function>")
	endif()
	if(TABBY_DECODE_FLAC)
		list(APPEND TABBY_SOURCES src/decode/decode-flac.c)
		list(APPEND TABBY_DECODER_NAMES TABBY_DEC_FLAC)
		math(EXPR TABBY_DECODER_BITS "${TABBY_DECODER_BITS} | 16")
		set_source_files_properties(src/decode/decode-flac.c PROPERTIES
			COMPILE_OPTIONS "$<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-Wno-unused-function>")
	endif()
endif()

if(TABBY_STREAM AND NOT (TABBY_DECODE AND TABBY_SFX))
	message(STATUS "tabby: TABBY_STREAM needs TABBY_DECODE and TABBY_SFX, so it's off")
	set(TABBY_STREAM OFF)
endif()
if(TABBY_STREAM)
	list(APPEND TABBY_SOURCES src/stream/stream.c src/stream/music.c src/stream/ring.c)
endif()

if(TABBY_SONG)
	list(APPEND TABBY_SOURCES src/song/song.c src/song/song-libc.c src/song/reader.c src/song/text.c
		src/song/samples.c src/song/edges.c src/song/load-669.c src/song/load-it.c src/song/load-xm.c src/song/load-s3m.c src/song/load-mod.c src/song/load-mtm.c src/song/load-stm.c src/song/load-okt.c src/song/load-ult.c src/song/load-far.c src/song/load-mdl.c src/song/load-psm.c src/song/load-mo3.c src/song/derive-bass.c
		src/song/derive-it.c src/song/edit.c src/song/edit-it-cell.c src/song/edit-samples.c src/song/edit-instruments.c src/song/edit-settings.c)
endif()

# The song code's and BASS player's logarithms and powers, and the player's sin, come from samebits'
# f64 module, so that they're the same on every system (samebits 1.0.0,
# github.com/sandboxmo-de/samebits), found through SAMEBITS_DIR or a samebits folder next to libtabby.
# SB_F64_REVISION names the module's results, bit for bit, so another revision is refused.
tabby_path_setting(SAMEBITS_DIR PATH "samebits' source folder (1.0.0); empty means a samebits folder next to libtabby")
if(TABBY_SONG AND TABBY_PLAYER)
	list(APPEND TABBY_SOURCES src/player/player.c src/player/bass/bass.c src/player/bass/bass-voice.c
		src/player/bass/bass-mix.c src/player/bass/bass-model.c
		src/player/it/it-control.c src/player/it/it-voice.c src/player/it/it-mix.c
		src/player/it/it-player.c src/player/it/it-state.c
		src/player/it/it-edit.c src/player/it/it-preview.c src/player/it/it-snapshot.c
		src/player/bass/bass-preview.c src/player/bass/bass-snapshot.c
		src/player/preview.c)
endif()
if(TABBY_SONG)
	if(GEOM_DIR AND NOT SAMEBITS_DIR)
		message(FATAL_ERROR "tabby: songs need samebits, not geom: set SAMEBITS_DIR to samebits 1.0.0's folder instead of GEOM_DIR")
	endif()
	set(TABBY_SAMEBITS_DIR "${SAMEBITS_DIR}")
	if(NOT TABBY_SAMEBITS_DIR AND EXISTS "${PROJECT_SOURCE_DIR}/../samebits")
		get_filename_component(TABBY_SAMEBITS_DIR "${PROJECT_SOURCE_DIR}/../samebits" ABSOLUTE)
	endif()
	if(NOT EXISTS "${TABBY_SAMEBITS_DIR}/include/samebits/f64.h")
		message(FATAL_ERROR "tabby: songs need samebits 1.0.0: set SAMEBITS_DIR, or put samebits next to libtabby")
	endif()
	file(STRINGS "${TABBY_SAMEBITS_DIR}/include/samebits/f64.h" TABBY_SAMEBITS_REVISION REGEX "^#define SB_F64_REVISION 2$")
	if(NOT TABBY_SAMEBITS_REVISION)
		message(FATAL_ERROR "tabby: ${TABBY_SAMEBITS_DIR} isn't samebits 1.0.0 (its f64 module isn't revision 2)")
	endif()
	list(APPEND TABBY_SOURCES ${TABBY_SAMEBITS_DIR}/src/f64/f64_exp.c ${TABBY_SAMEBITS_DIR}/src/f64/f64_trig.c)
endif()

if(TABBY_DECODER_NAMES)
	list(JOIN TABBY_DECODER_NAMES " | " TABBY_DECODER_MASK)
else()
	set(TABBY_DECODER_MASK 0)
endif()

set(TABBY_CONFIG_INCLUDE "")
if(TABBY_CONFIG)
	get_filename_component(TABBY_CONFIG_ABS "${TABBY_CONFIG}" ABSOLUTE)
	set(TABBY_CONFIG_INCLUDE "#include \"${TABBY_CONFIG_ABS}\"")
endif()
configure_file(cmake/tabby-cmake-config.h.in tabby-cmake-config.h @ONLY)

add_library(tabby STATIC ${TABBY_SOURCES})
add_library(tabby::tabby ALIAS tabby)

target_include_directories(tabby PUBLIC
	$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
	$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_include_directories(tabby PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(tabby PRIVATE
	"TABBY_USER_CONFIG=\"${PROJECT_BINARY_DIR}/tabby-cmake-config.h\"")
if(TABBY_SONG)
	target_include_directories(tabby PRIVATE ${TABBY_SAMEBITS_DIR}/include)
endif()
# A player's events go on the effects pool's event ring; without the pool
# there's no ring, and asking for events is an argument error.
if(TABBY_SONG AND TABBY_PLAYER AND NOT TABBY_SFX)
	target_compile_definitions(tabby PRIVATE TABBY_PLAYER_NO_EVENTS)
endif()
set_target_properties(tabby PROPERTIES
	C_STANDARD 99
	C_STANDARD_REQUIRED ON
	C_EXTENSIONS OFF
	POSITION_INDEPENDENT_CODE ON)

# Results mustn't depend on whether the compiler fuses multiply-adds.
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
	target_compile_options(tabby PRIVATE -ffp-contract=off)
	if(TABBY_TOP_LEVEL)
		target_compile_options(tabby PRIVATE -Wall -Wextra -pedantic)
	endif()
elseif(MSVC)
	target_compile_options(tabby PRIVATE /fp:precise)
endif()

include(CheckLibraryExists)
check_library_exists(m pow "" TABBY_HAVE_LIBM)
if(TABBY_HAVE_LIBM)
	target_link_libraries(tabby PUBLIC m)
endif()

# ---------------------------------------------------------------------------------------------
# tabby-dump, the song model's structural dump (TESTPLAN-song-loaders 3)

if(TABBY_SONG AND (TABBY_BUILD_TOOLS OR TABBY_BUILD_TESTS))
	add_library(tabby-song-dump STATIC tools/dump/song-dump.c tools/dump/sha256.c)
	set_target_properties(tabby-song-dump PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
	target_include_directories(tabby-song-dump PUBLIC src/song tools/dump)
	target_link_libraries(tabby-song-dump PUBLIC tabby)
	add_executable(tabby-dump tools/tabby-dump.c)
	set_target_properties(tabby-dump PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
	target_link_libraries(tabby-dump PRIVATE tabby-song-dump)
endif()

# tabby-play, the player's render driver, with the reference renders' command line
if(TABBY_SONG AND TABBY_PLAYER AND (TABBY_BUILD_TOOLS OR TABBY_BUILD_TESTS))
	add_executable(tabby-play tools/tabby-play.c tools/tabby-play-args.c)
	set_target_properties(tabby-play PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
	target_include_directories(tabby-play PRIVATE src)
	target_link_libraries(tabby-play PRIVATE tabby)
endif()

# ---------------------------------------------------------------------------------------------
# Tests

if(TABBY_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
	include(CTest)
endif()

if(TABBY_BUILD_TESTS AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
	find_program(TABBY_SH sh)
	if(NOT TABBY_SH)
		message(STATUS "tabby: no sh found, so only the tests that don't need it are registered")
	endif()
	set(TABBY_TEST_DIR "${PROJECT_BINARY_DIR}/test-work")
	file(MAKE_DIRECTORY "${TABBY_TEST_DIR}")

	if(TABBY_AX)
		add_executable(tabby-gen-ax-coefs tools/gen-ax-coefs.c)
		add_executable(tabby-ax-probe tests/ax/ax-probe.c)
		target_compile_definitions(tabby-ax-probe PRIVATE TABBY)
		target_include_directories(tabby-ax-probe PRIVATE tests/ax)
		add_executable(tabby-ax-coefs-load tests/ax/coefs-load.c)
		foreach(t tabby-gen-ax-coefs tabby-ax-probe tabby-ax-coefs-load)
			set_target_properties(${t} PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
			if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
				target_compile_options(${t} PRIVATE -ffp-contract=off)
			endif()
		endforeach()
		target_link_libraries(tabby-ax-probe PRIVATE tabby)
		target_link_libraries(tabby-ax-coefs-load PRIVATE tabby)
		if(TABBY_HAVE_LIBM)
			target_link_libraries(tabby-gen-ax-coefs PRIVATE m)
		endif()

		if(TABBY_SH)
			add_test(NAME ax-gate0-table
				COMMAND ${TABBY_SH} ${PROJECT_SOURCE_DIR}/tests/ax/gate0.sh
					$<TARGET_FILE:tabby-gen-ax-coefs> $<TARGET_FILE:tabby-ax-probe>
					$<TARGET_FILE:tabby-ax-coefs-load> ${TABBY_TEST_DIR}/ax)
			add_test(NAME ax-gate1-probe
				COMMAND ${TABBY_SH} -c "\"$1\" facts | diff \"$2\" -" sh
					$<TARGET_FILE:tabby-ax-probe>
					${PROJECT_SOURCE_DIR}/tests/ax/ax-probe-facts-576c976d.txt)
		endif()
	endif()

	# The decode cases build files of every format, so they need all five readers.
	if(TABBY_DECODE AND TABBY_DECODE_WAV AND TABBY_DECODE_AU AND TABBY_DECODE_MP3
	   AND TABBY_DECODE_VORBIS AND TABBY_DECODE_FLAC)
		add_executable(tabby-decode-test tests/decode/decode-test.c)
		set_target_properties(tabby-decode-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_link_libraries(tabby-decode-test PRIVATE tabby)
		foreach(c wav_encodings au_encodings g711 rounding wav_structure wav_no_pad arguments mp3 vorbis vorbis_floor0 flac
		          error_string allocator)
			add_test(NAME decode-${c} COMMAND tabby-decode-test ${c})
		endforeach()
		add_test(NAME decode-fuzz-lite COMMAND tabby-decode-test malformed)
		if(TABBY_SH)
			add_test(NAME decode-hashes
				COMMAND ${TABBY_SH} ${PROJECT_SOURCE_DIR}/tests/decode/check-hashes.sh
					$<TARGET_FILE:tabby-decode-test> ${TABBY_TEST_DIR}/decode-hashes.txt)
		endif()
	elseif(TABBY_DECODE)
		message(STATUS "tabby: some decoders are off, so the decode tests aren't registered")
	endif()
	if(TABBY_DECODE AND TABBY_DECODE_VORBIS)
		# includes stb_vorbis's source, so it doesn't link the library
		add_executable(tabby-vorbis-tables-test tests/decode/vorbis-tables-test.c)
		set_target_properties(tabby-vorbis-tables-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_compile_options(tabby-vorbis-tables-test PRIVATE
			$<$<C_COMPILER_ID:GNU,Clang,AppleClang>:-ffp-contract=off -Wno-unused-function>)
		if(NOT WIN32)
			target_link_libraries(tabby-vorbis-tables-test PRIVATE m)
		endif()
		add_test(NAME decode-vorbis-tables COMMAND tabby-vorbis-tables-test)
	endif()

	if(TABBY_SFX)
		add_executable(tabby-sfx-test tests/sfx/sfx-test.c)
		target_include_directories(tabby-sfx-test PRIVATE src)
		add_executable(tabby-sfx-check tests/sfx/sfx-check.c)
		add_executable(tabby-asset-test tests/sfx/asset-test.c)
		target_include_directories(tabby-asset-test PRIVATE src)
		foreach(t tabby-sfx-test tabby-sfx-check tabby-asset-test)
			set_target_properties(${t} PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
			target_link_libraries(${t} PRIVATE tabby)
		endforeach()
		foreach(c options sound_errors voice_errors gain_table volume_pan formats nearest
		          status_timing loop_seam order_and_blocks loop_region rate_change gain_ramp silent_position sound_sharing
		          last_frame stream bass_values allocator)
			add_test(NAME sfx-${c} COMMAND tabby-sfx-test ${c})
		endforeach()
		foreach(c same_output let_finish fade stop no_voices refcount event_order arguments)
			add_test(NAME asset-${c} COMMAND tabby-asset-test ${c})
		endforeach()
		if(TABBY_SH)
			add_test(NAME tabby-sfx-check
				COMMAND ${TABBY_SH} ${PROJECT_SOURCE_DIR}/tests/sfx/check-sfx.sh
					$<TARGET_FILE:tabby-sfx-check> ${TABBY_TEST_DIR}/sfx-check.txt)
		endif()
	endif()

	if(TABBY_SONG AND TABBY_PLAYER)
		add_executable(tabby-player-test tests/player/player-test.c tools/dump/sha256.c)
		set_target_properties(tabby-player-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_include_directories(tabby-player-test PRIVATE src tools/dump ${TABBY_SAMEBITS_DIR}/include)
		add_test(NAME player-math COMMAND tabby-player-test math)
		add_test(NAME player-stopback COMMAND tabby-player-test stopback ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-delay-repeat COMMAND tabby-player-test delay-repeat ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-gslide-delay COMMAND tabby-player-test gslide-delay ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-tremor-note COMMAND tabby-player-test tremor-note ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-s3m-effects COMMAND tabby-player-test s3m-effects ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-loud-ramps COMMAND tabby-player-test loud-ramps ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-wild-filter COMMAND tabby-player-test wild-filter ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-xm-loop COMMAND tabby-player-test xm-loop ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-left-loop COMMAND tabby-player-test left-loop ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-rates COMMAND tabby-player-test rates
			${PROJECT_SOURCE_DIR}/tests/player/e00-renders.txt ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-note-cut COMMAND tabby-player-test note-cut ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-blank-patterns COMMAND tabby-player-test blank-patterns ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-import-rules COMMAND tabby-player-test import-rules ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-posloop COMMAND tabby-player-test posloop ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-restarts COMMAND tabby-player-test restarts ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-s6x-row COMMAND tabby-player-test s6x-row ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		target_link_libraries(tabby-player-test PRIVATE tabby)
		add_test(NAME player-renders COMMAND tabby-player-test renders
			${PROJECT_SOURCE_DIR}/tests/player/vectors ${PROJECT_SOURCE_DIR}/tests/player/renders.txt)
		file(GLOB TABBY_MTM_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mtm-*.mtm
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mtm-*.mo3)
		list(SORT TABBY_MTM_FILES)
		list(SORT TABBY_MTM_FILES)
		add_test(NAME player-mtm-rules COMMAND tabby-player-test rules
			${PROJECT_SOURCE_DIR}/tests/player/mtm-renders.txt ${TABBY_MTM_FILES})
		file(GLOB TABBY_XM_MOD_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mod-*.mod
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xm-*.xm ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xma-*.xm
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3-z-*.mo3)
		# the results are retail BASS's
		list(SORT TABBY_XM_MOD_FILES)
		add_test(NAME player-xm-mod-rules COMMAND tabby-player-test rules
			${PROJECT_SOURCE_DIR}/tests/player/xm-mod-renders.txt ${TABBY_XM_MOD_FILES})
		foreach(kind add again cutnum cutnum2 held numg numlast pansur r rows s00 s60 s9f s9i scutg sur169 sur26 tempo ticks time vibmiss vibnum volpan vw)
			file(GLOB files ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-s3m-${kind}-*.s3m)
			list(APPEND TABBY_S3M_FILES ${files})
		endforeach()
		file(GLOB files ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3-s3m-*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3s3m-*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3s-off*-*.mo3)
		list(APPEND TABBY_S3M_FILES ${files})
		# only for the edit test
		list(FILTER TABBY_S3M_FILES EXCLUDE REGEX "/p-s3m-add-volumes\\.s3m$")
		list(SORT TABBY_S3M_FILES)
		add_test(NAME player-s3m-rules COMMAND tabby-player-test rules
			${PROJECT_SOURCE_DIR}/tests/player/s3m-renders.txt ${TABBY_S3M_FILES})
		file(GLOB TABBY_IT_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/it-rules/*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/*.mo3)
		list(SORT TABBY_IT_RULE_FILES)
		add_test(NAME player-it-rules COMMAND tabby-player-test rules
			${PROJECT_SOURCE_DIR}/tests/player/it-rules-renders.txt ${TABBY_IT_RULE_FILES})
		file(GLOB TABBY_MO3_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/*.mo3)
		list(SORT TABBY_MO3_RULE_FILES)
		add_test(NAME player-mo3-rules COMMAND tabby-player-test rules
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules-renders.txt ${TABBY_MO3_RULE_FILES})
		file(GLOB TABBY_CASE_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/case-rules/*)
		list(SORT TABBY_CASE_RULE_FILES)
		add_test(NAME player-case-rules COMMAND tabby-player-test rules
			${PROJECT_SOURCE_DIR}/tests/player/case-rules-renders.txt ${TABBY_CASE_RULE_FILES})
		file(GLOB TABBY_NOTE_VALUE_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3-nv*-*.mo3)
		list(SORT TABBY_NOTE_VALUE_FILES)
		add_test(NAME player-note-value-rules COMMAND tabby-player-test rules
			${PROJECT_SOURCE_DIR}/tests/player/note-value-renders.txt ${TABBY_NOTE_VALUE_FILES})
		add_test(NAME player-oom COMMAND tabby-player-test oom ${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-options COMMAND tabby-player-test options
			${PROJECT_SOURCE_DIR}/tests/player/vectors)
		add_test(NAME player-formats COMMAND tabby-player-test formats
			${PROJECT_SOURCE_DIR}/tests/player/vectors)
		file(GLOB TABBY_PLAYER_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/*.it
			${PROJECT_SOURCE_DIR}/tests/song/vectors/it/*.it ${PROJECT_SOURCE_DIR}/tests/song/vectors/xm/*.xm
			${PROJECT_SOURCE_DIR}/tests/song/vectors/s3m/*.s3m)
		file(GLOB TABBY_PLAYER_MORE_FILES ${PROJECT_SOURCE_DIR}/tests/song/vectors/mod/*.mod
			${PROJECT_SOURCE_DIR}/tests/song/vectors/mo3/*.mo3
			${PROJECT_SOURCE_DIR}/tests/song/vectors/669/*.669 ${PROJECT_SOURCE_DIR}/tests/song/vectors/mtm/*.mtm
			${PROJECT_SOURCE_DIR}/tests/song/vectors/stm/*.stm
			${PROJECT_SOURCE_DIR}/tests/song/vectors/ult/*.ult
			${PROJECT_SOURCE_DIR}/tests/song/vectors/okt/*.okt
			${PROJECT_SOURCE_DIR}/tests/song/vectors/far/*.far
			${PROJECT_SOURCE_DIR}/tests/song/vectors/mdl/*.mdl
			${PROJECT_SOURCE_DIR}/tests/song/vectors/psm/*.psm)
		list(SORT TABBY_PLAYER_FILES)
		list(SORT TABBY_PLAYER_MORE_FILES)
		file(GLOB TABBY_SILENT_XM_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xm-e-*.xm
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xm-c-never-*.xm)
		list(SORT TABBY_SILENT_XM_FILES)
		add_test(NAME player-seeks COMMAND tabby-player-test seeks ${TABBY_PLAYER_FILES}
			${TABBY_SILENT_XM_FILES})
		file(GLOB TABBY_REBIND_FILES ${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-r-car*-lc*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-r-gh-a-*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-r-it-number-*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-r2-c4-*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-r2-cw-pitch-*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-susoff-fn-off-q-*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-gap-next18-*q*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-offqe-*-0-1.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-ppmap-*.it
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-it-base-2-*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-it-ppmap-*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-past-it*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-mtm-top-loop-1*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-xm-vcv4-A*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-xm-offe9-*.xm
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-mod-miss-2*.mod)
		list(SORT TABBY_REBIND_FILES)
		add_test(NAME player-rebind-points COMMAND tabby-player-test rebind-points ${TABBY_REBIND_FILES})
		foreach(c events mute rebind max-rate mono fuzz)
			add_test(NAME player-${c} COMMAND tabby-player-test ${c} ${TABBY_PLAYER_FILES}
				${TABBY_PLAYER_MORE_FILES})
		endforeach()
		add_executable(tabby-it-player-test tests/player/it-player-test.c tools/dump/sha256.c)
		set_target_properties(tabby-it-player-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_include_directories(tabby-it-player-test PRIVATE src tools/dump)
		target_link_libraries(tabby-it-player-test PRIVATE tabby)
		file(GLOB TABBY_IT_RENDER_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/*.it)
		list(SORT TABBY_IT_RENDER_FILES)
		add_test(NAME it-player-renders COMMAND tabby-it-player-test renders
			${PROJECT_SOURCE_DIR}/tests/player/it-renders.txt ${TABBY_IT_RENDER_FILES})
		file(GLOB TABBY_EDIT_VECTORS ${PROJECT_SOURCE_DIR}/tests/player/edit-vectors/*)
		list(SORT TABBY_EDIT_VECTORS)
		add_test(NAME it-player-reference COMMAND tabby-it-player-test reference
			${PROJECT_SOURCE_DIR}/tests/player/edit-renders.txt ${TABBY_EDIT_VECTORS})
		file(GLOB TABBY_IT_STOP_FILES ${PROJECT_SOURCE_DIR}/tests/player/it-stop/*.it)
		add_test(NAME it-player-stops COMMAND tabby-it-player-test stops
			${PROJECT_SOURCE_DIR}/tests/player/it-stop-renders.txt ${TABBY_IT_STOP_FILES})
		add_test(NAME it-player-stops-borrow COMMAND tabby-it-player-test stops
			${PROJECT_SOURCE_DIR}/tests/player/it-stop-renders.txt ${TABBY_IT_STOP_FILES})
		set_tests_properties(it-player-stops-borrow PROPERTIES ENVIRONMENT TABBY_TEST_BORROW=1)
		foreach(c forms seeks durations speed-0 events mute rebind empty-envelope gaussian options states edits oom fuzz fuzz-states
				tracker-mute mute-tail mute-mark voice-limit past-count restored-pan tracker-compat pitch-range idle tracker-key rebind-numbers snapshot-units key-midi)
			add_test(NAME it-player-${c} COMMAND tabby-it-player-test ${c} ${TABBY_PLAYER_FILES}
				${TABBY_PLAYER_MORE_FILES})
		endforeach()
		add_executable(tabby-edit-test tests/player/edit-test.c)
		set_target_properties(tabby-edit-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_include_directories(tabby-edit-test PRIVATE src)
		target_link_libraries(tabby-edit-test PRIVATE tabby)
		# a file or two for each rule of the BASS player's that only the player tests' songs show
		foreach(f held-i0a-3-0-g held-r48-4-2-note s00-2-num-alone s00-4-note-alone scutg-cut-2g-1
				scutg-note-l-noteg vw-down vw-wv-ff-10)
			list(APPEND TABBY_EDIT_S3M_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-s3m-${f}.s3m)
		endforeach()
		set(TABBY_RULE_FILES ${TABBY_EDIT_S3M_FILES})
		foreach(f first-none-num-c-bare miss9-20-twice prepan-840-num range-25-gxx range-28-num
				rwave-43-1-two rwave-77-6)
			list(APPEND TABBY_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mod-${f}.mod)
		endforeach()
		foreach(f miss9-01-noloop miss9-20-twice rwave-43-1-two rwave-77-6)
			list(APPEND TABBY_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mtm-${f}.mtm)
		endforeach()
		foreach(f ami--110-ft56 ami-sweep-100 arp-l-48-84-f0 arp2-n91-11 fail-first-num7u-d fail-offset-p8-u
				first-none-num-c-bare gh-i0d-w0f-left-0 gh3-v8-04-g-12 ghn-notenum-40-40-01 gliss-31-a-300
				gliss-off-b hold-7a4-r12-bare-0 left2-gliss-30-300-arr-note left2-trem-21-13-num-2
				low-ff-10-vib miss-missfirst-5-40-7-100 miss9-20-twice mk-note97n-97-notenum
				prepan-off-c4-numa range--60-gxx range-200-bare rwave-77-6 vcs-64-104-x-300
				vcs-f3-500-x-300)
			list(APPEND TABBY_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xm-${f}.xm)
		endforeach()
		foreach(f p-mod-e9-3-e91.mod p-mod-e9-7-slid.mod p-mod-gliss-3-top1.mod p-mod-miss-5-a.mod
				p-mtm-e9-3-e91.mtm p-mtm-smp3-746-old.mtm p-s3m-qrep-3-cutrow-q01.s3m p-s3m-qrep-q02.s3m
				p-xm-smp-mem-X-s2.xm p-xm-smp2-cnt-offA-R2.xm p-xm-smp2-rep-G.xm)
			list(APPEND TABBY_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/case-rules/${f})
		endforeach()
		list(APPEND TABBY_RULE_FILES ${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-xm-vcv2-gap-e8.mo3
			${PROJECT_SOURCE_DIR}/tests/song/vectors/it/h23-old-layout.it)
		foreach(c api position same fresh it-form slides it-cell it-cell-sound restart form-back samples voices moves instruments envelopes settings tuning previews let-go held rebind-others oom fuzz)
			add_test(NAME edit-${c} COMMAND tabby-edit-test ${c} ${TABBY_PLAYER_FILES}
				${TABBY_PLAYER_MORE_FILES} ${TABBY_EDIT_S3M_FILES} ${TABBY_EDIT_VECTORS})
		endforeach()
		file(GLOB TABBY_ADD_CHANNEL_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-*-add-*)
		# the same songs with sample points borrowed from the test (tests/lend.h)
		add_test(NAME player-renders-borrow COMMAND tabby-player-test renders
			${PROJECT_SOURCE_DIR}/tests/player/vectors ${PROJECT_SOURCE_DIR}/tests/player/renders.txt)
		add_test(NAME it-player-renders-borrow COMMAND tabby-it-player-test renders
			${PROJECT_SOURCE_DIR}/tests/player/it-renders.txt ${TABBY_IT_RENDER_FILES})
		set_tests_properties(player-renders-borrow it-player-renders-borrow PROPERTIES ENVIRONMENT TABBY_TEST_BORROW=1)
		foreach(c same samples voices moves previews oom fuzz)
			add_test(NAME edit-${c}-borrow COMMAND tabby-edit-test ${c} ${TABBY_PLAYER_FILES}
				${TABBY_PLAYER_MORE_FILES} ${TABBY_EDIT_VECTORS})
			set_tests_properties(edit-${c}-borrow PROPERTIES ENVIRONMENT TABBY_TEST_BORROW=1)
		endforeach()
		add_test(NAME edit-add-channel COMMAND tabby-edit-test add-channel ${TABBY_ADD_CHANNEL_FILES})
		file(GLOB TABBY_HIGH_NOTE_FILES ${PROJECT_SOURCE_DIR}/tests/song/vectors/mo3/o13-notes-*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3-s3m-*-notes-60.mo3)
		add_test(NAME edit-high-notes COMMAND tabby-edit-test high-notes ${TABBY_HIGH_NOTE_FILES})
		add_test(NAME edit-past-bank COMMAND tabby-edit-test past-bank
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-v3-it-gap-heldoff-off1-g-tremor-s-it.mo3
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-v3-it-gap-tremor18-g1-15-io-it.mo3)
		file(GLOB TABBY_VOLUME_FILES ${PROJECT_SOURCE_DIR}/tests/song/vectors/mod/m01-t-*.mod
			${PROJECT_SOURCE_DIR}/tests/song/vectors/mtm/t02-*.mtm ${PROJECT_SOURCE_DIR}/tests/song/vectors/far/*.far
			${PROJECT_SOURCE_DIR}/tests/song/vectors/mdl/*.mdl ${PROJECT_SOURCE_DIR}/tests/song/vectors/psm/*.psm
			${PROJECT_SOURCE_DIR}/tests/song/given/mdl/*.mdl ${PROJECT_SOURCE_DIR}/tests/song/given/psm/*.psm)
		add_test(NAME edit-volumes COMMAND tabby-edit-test volumes ${TABBY_VOLUME_FILES})
		foreach(f it xm s3m mod mtm mo3)
			file(GLOB TABBY_RESEND_PART ${PROJECT_SOURCE_DIR}/tests/song/vectors/${f}/*.${f})
			list(APPEND TABBY_RESEND_FILES ${TABBY_RESEND_PART})
		endforeach()
		file(GLOB TABBY_RESEND_PART ${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-load-used-*.it
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3-z-m*-orders-0-25?-0.mo3)
		list(APPEND TABBY_RESEND_FILES ${TABBY_RESEND_PART})
		list(APPEND TABBY_RESEND_FILES ${TABBY_RULE_FILES})
		add_test(NAME edit-resend COMMAND tabby-edit-test resend ${TABBY_RESEND_FILES})
		add_test(NAME edit-resend-borrow COMMAND tabby-edit-test resend ${TABBY_RESEND_FILES})
		set_tests_properties(edit-resend-borrow PROPERTIES ENVIRONMENT TABBY_TEST_BORROW=1)
		file(GLOB TABBY_IGNORED_NOTE_FILES ${PROJECT_SOURCE_DIR}/tests/song/vectors/mo3/o13-held-*.mo3)
		add_test(NAME edit-ignored-notes COMMAND tabby-edit-test ignored-notes ${TABBY_IGNORED_NOTE_FILES}
			${TABBY_NOTE_VALUE_FILES})
		file(GLOB TABBY_S3M_PAN_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-s3m-volpan-???.s3m
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-s3m-sur169-v169-*.s3m)
		# the IT form of an S3M's cell has no place for SA1
		list(FILTER TABBY_S3M_PAN_FILES EXCLUDE REGEX "-v169-sa1-")
		add_test(NAME edit-s3m-pans COMMAND tabby-edit-test s3m-pans ${TABBY_S3M_PAN_FILES})
		file(GLOB TABBY_S3M_VOLUME_FILES ${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-vol-*-alone.s3m
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-vol-*-before.s3m
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-vol-*-cut.s3m
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-vol-none-*.s3m
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-gsd-on-n-*.s3m)
		# the IT rules empty a cell with an SD0
		list(FILTER TABBY_S3M_VOLUME_FILES EXCLUDE REGEX "-5-0-0")
		add_test(NAME edit-s3m-volumes COMMAND tabby-edit-test s3m-volumes ${TABBY_S3M_VOLUME_FILES})
		file(GLOB TABBY_UNUSED_CHANNEL_FILES ${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-unch-*-both-hold.s3m
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-unch2-own-*-before.s3m
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-s3m-unch2-two-*.s3m)
		add_test(NAME edit-unused-channels COMMAND tabby-edit-test unused-channels ${TABBY_UNUSED_CHANNEL_FILES})
		foreach(k case-rules/p-xm-tick*-vol.xm case-rules/p-xm-tick*-pan.xm case-rules/p-xm-swenv-hi-*.xm
			case-rules/p-xm-swenv-pan-hi-*.xm case-rules/p-xm-swvib-*-e92.xm it-rules/p-it-left2-filt-*-f.it
			it-rules/p-it-left2-filt-*-p.it it-rules/p-it-left-old-*.it it-rules/p-it-left2-old-*.it
			it-rules/p-it-plev-*-1-n.it it-rules/p-it-plev-*-8-n.it)
			file(GLOB TABBY_SAME_CELL_FILES ${PROJECT_SOURCE_DIR}/tests/player/${k})
			list(SORT TABBY_SAME_CELL_FILES)
			list(APPEND TABBY_NEXT_INSTRUMENTS_FILES ${TABBY_SAME_CELL_FILES})
		endforeach()
		add_test(NAME edit-next-instruments COMMAND tabby-edit-test next-instruments ${TABBY_NEXT_INSTRUMENTS_FILES})
		file(GLOB TABBY_OTHER_ENVELOPE_FILES ${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-offqb-*-none-1-2.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-offqe-*-none-?-0-1.it)
		foreach(c moves instruments)
			add_test(NAME edit-${c}-other-envelope COMMAND tabby-edit-test ${c} ${TABBY_OTHER_ENVELOPE_FILES})
		endforeach()
		file(GLOB TABBY_WILD_SPEED_FILES ${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-s3m-c2s-*-fast.mo3)
		add_test(NAME edit-settings-wild-speed COMMAND tabby-edit-test settings ${TABBY_WILD_SPEED_FILES})
		file(GLOB TABBY_MOD_PERIOD_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mod-range-*.mod)
		add_test(NAME edit-mod-periods COMMAND tabby-edit-test mod-periods ${TABBY_MOD_PERIOD_FILES})
		file(GLOB TABBY_TRACK_END_FILES ${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-past-*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-xm-vcv[23]-*.mo3
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3-s3m-*-notes-60.mo3)
		list(SORT TABBY_TRACK_END_FILES)
		add_test(NAME edit-track-ends COMMAND tabby-edit-test track-ends ${TABBY_TRACK_END_FILES})
		file(GLOB TABBY_RUNNING_ENVELOPE_FILES ${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-envsw-*.it
			${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-gap-stopqe-*-ioc.it
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-xm-swenv-*.xm
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-xm-swvib-*.xm
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-xm-swenv-*.mo3)
		add_test(NAME edit-running-envelopes COMMAND tabby-edit-test running-envelopes ${TABBY_RUNNING_ENVELOPE_FILES})
		file(GLOB TABBY_ENVELOPE_SLOT_FILES ${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-xm-koff3-sus-j?*-off2.xm
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-xm-koff6-sus-j?*-off2.mo3
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-xm-eneg-*-x-[36]*[85].xm
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-xm-eneg-*-x-[36]*[85].mo3)
		list(FILTER TABBY_ENVELOPE_SLOT_FILES EXCLUDE REGEX "zero-off2")
		add_test(NAME edit-envelope-slots COMMAND tabby-edit-test envelope-slots ${TABBY_ENVELOPE_SLOT_FILES})
		file(GLOB TABBY_MO3_TUNING_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mo3-s3m-*-notes-60.mo3
			${PROJECT_SOURCE_DIR}/tests/player/mo3-rules/p-mo3-mtm-dir-50-57-45-miss3-50?.mo3)
		add_test(NAME edit-mo3-tunings COMMAND tabby-edit-test mo3-tunings ${TABBY_MO3_TUNING_FILES})
		add_test(NAME edit-missing-e9 COMMAND tabby-edit-test missing-e9
			${PROJECT_SOURCE_DIR}/tests/player/case-rules/p-mtm-e9-3-e91.mtm)
		add_executable(tabby-live-test tests/player/live-test.c)
		set_target_properties(tabby-live-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_include_directories(tabby-live-test PRIVATE src)
		target_link_libraries(tabby-live-test PRIVATE tabby)
		# the rows case needs songs with an E0x and XMs
		file(GLOB TABBY_LIVE_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-mod-e00-*.mod
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xm-j-*.xm)
		list(SORT TABBY_LIVE_FILES)
		foreach(c transport loop rows states record notes note-fuzz preview beside pool snapshot formats played oom pool-fuzz)
			add_test(NAME live-${c} COMMAND tabby-live-test ${c} ${TABBY_PLAYER_FILES}
				${TABBY_PLAYER_MORE_FILES} ${TABBY_LIVE_FILES})
		endforeach()
		file(GLOB TABBY_RESTART_FILES ${PROJECT_SOURCE_DIR}/tests/player/restarts/*)
		list(SORT TABBY_RESTART_FILES)
		set(TABBY_BROKEN_FILTER_FILES)
		foreach(f d0-14-127-40.it d0-30-127-127.it d2-9-127-127-x.it d2-14-60-60-x.it)
			list(APPEND TABBY_BROKEN_FILTER_FILES ${PROJECT_SOURCE_DIR}/tests/player/it-rules/p-it-swdeep-${f})
		endforeach()
		add_test(NAME live-broken-filters COMMAND tabby-live-test broken-filters ${TABBY_BROKEN_FILTER_FILES})
		add_test(NAME live-restarts COMMAND tabby-live-test restarts ${TABBY_RESTART_FILES}
			${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xm-f00.xm ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-xm-f00-first.xm)
		add_executable(tabby-play-args-test tests/player/play-args-test.c tools/tabby-play-args.c)
		set_target_properties(tabby-play-args-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_include_directories(tabby-play-args-test PRIVATE src tools)
		target_link_libraries(tabby-play-args-test PRIVATE tabby)
		add_test(NAME play-args COMMAND tabby-play-args-test)
	endif()

	# The BASS player's tables are checked against their generator.
	add_executable(tabby-gen-bass-tables tools/gen-bass-tables.c)
	set_target_properties(tabby-gen-bass-tables PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
	if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
		target_compile_options(tabby-gen-bass-tables PRIVATE -ffp-contract=off)
	endif()
	if(TABBY_HAVE_LIBM)
		target_link_libraries(tabby-gen-bass-tables PRIVATE m)
	endif()
	if(TABBY_SH)
		add_test(NAME bass-tables
			COMMAND ${TABBY_SH} -c "\"$1\" | diff \"$2\" -" sh
				$<TARGET_FILE:tabby-gen-bass-tables>
				${PROJECT_SOURCE_DIR}/src/player/bass/bass_tables.h)
	endif()

	# Like the decode cases, the stream cases use files of every format.
	if(TABBY_STREAM AND TABBY_DECODE_WAV AND TABBY_DECODE_AU AND TABBY_DECODE_MP3 AND TABBY_DECODE_VORBIS
	   AND TABBY_DECODE_FLAC)
		add_executable(tabby-stream-test tests/stream/stream-test.c)
		set_target_properties(tabby-stream-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_include_directories(tabby-stream-test PRIVATE src)
		target_link_libraries(tabby-stream-test PRIVATE tabby)
		add_executable(tabby-step-test tests/decode/step-test.c)
		set_target_properties(tabby-step-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_link_libraries(tabby-step-test PRIVATE tabby)
		foreach(c step_equal step_budget step_dest step_arguments scan_mp3 wav_cache id3_flac)
			add_test(NAME step-${c} COMMAND tabby-step-test ${c})
		endforeach()
		foreach(c arguments equal seek window loop music_voice music_fade music_pause music_api allocator)
			add_test(NAME stream-${c} COMMAND tabby-stream-test ${c})
		endforeach()
		add_test(NAME stream-fuzz-lite COMMAND tabby-stream-test fuzz)
		add_executable(tabby-ring-test tests/stream/ring-test.c)
		set_target_properties(tabby-ring-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_include_directories(tabby-ring-test PRIVATE src)
		target_link_libraries(tabby-ring-test PRIVATE tabby)
		# the stress case runs a producer thread where there are pthreads
		set(THREADS_PREFER_PTHREAD_FLAG ON)
		find_package(Threads)
		if(CMAKE_USE_PTHREADS_INIT)
			target_compile_definitions(tabby-ring-test PRIVATE RT_THREADS)
			target_link_libraries(tabby-ring-test PRIVATE Threads::Threads)
		endif()
		foreach(c arguments pcm_stream byte_stream music_equal underrun stress)
			add_test(NAME ring-${c} COMMAND tabby-ring-test ${c})
		endforeach()
	elseif(TABBY_STREAM)
		message(STATUS "tabby: some decoders are off, so the stream tests aren't registered")
	endif()

	if(TABBY_SONG)
		add_executable(tabby-song-test tests/song/song-test.c)
		set_target_properties(tabby-song-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_link_libraries(tabby-song-test PRIVATE tabby-song-dump)
		foreach(c reader codepage compat_table sha256 tune macro_parse counting api vectors oom fuzz)
			add_test(NAME song-${c} COMMAND tabby-song-test ${c} ${PROJECT_SOURCE_DIR}/tests/song/vectors/it)
		endforeach()
		foreach(v it xm s3m mod mo3 669 mtm stm okt ult far mdl psm)
			foreach(c borrow borrow-edit borrow-fuzz)
				add_test(NAME song-${v}-${c} COMMAND tabby-song-test ${c} ${PROJECT_SOURCE_DIR}/tests/song/vectors/${v})
			endforeach()
		endforeach()
		foreach(v xm s3m mod mo3 669 mtm stm okt ult far mdl psm)
			foreach(c vectors oom)
				add_test(NAME song-${v}-${c} COMMAND tabby-song-test ${c} ${PROJECT_SOURCE_DIR}/tests/song/vectors/${v})
			endforeach()
		endforeach()
		foreach(v mdl psm)
			add_test(NAME song-${v}-given COMMAND tabby-song-test vectors ${PROJECT_SOURCE_DIR}/tests/song/given/${v})
		endforeach()
		foreach(v xm s3m mod mo3)
			add_test(NAME song-${v}-fuzz COMMAND tabby-song-test fuzz ${PROJECT_SOURCE_DIR}/tests/song/vectors/${v})
		endforeach()
		# the player tests' S3Ms, as in the Makefile
		file(GLOB TABBY_S3M_IMPORT_FILES ${PROJECT_SOURCE_DIR}/tests/player/vectors/p-s3m-*.s3m)
		list(SORT TABBY_S3M_IMPORT_FILES)
		set(TABBY_S3M_FUZZ_FILES ${TABBY_S3M_IMPORT_FILES})
		list(FILTER TABBY_S3M_FUZZ_FILES INCLUDE REGEX "/p-s3m-(.*1\\.s3m|(add|break|cut-|pan|s9i|special|volume).*)$")
		foreach(c borrow borrow-edit)
			add_test(NAME song-player-s3m-${c} COMMAND tabby-song-test ${c} ${TABBY_S3M_IMPORT_FILES})
		endforeach()
		foreach(c fuzz-short borrow-fuzz)
			add_test(NAME song-player-s3m-${c} COMMAND tabby-song-test ${c} ${TABBY_S3M_FUZZ_FILES})
		endforeach()
		# make check-song-fuzz-long runs these in full
		foreach(v 669 mtm stm okt ult far mdl psm)
			add_test(NAME song-${v}-fuzz COMMAND tabby-song-test fuzz-short ${PROJECT_SOURCE_DIR}/tests/song/vectors/${v})
		endforeach()
	endif()

	if(TABBY_SH)
		set(TABBY_REACH_FLAGS)
		if(TABBY_AX)
			list(APPEND TABBY_REACH_FLAGS -DTABBY_REACH_AX)
		endif()
		if(TABBY_DECODE)
			list(APPEND TABBY_REACH_FLAGS -DTABBY_REACH_DECODE)
		endif()
		if(TABBY_SFX)
			list(APPEND TABBY_REACH_FLAGS -DTABBY_REACH_SFX)
		endif()
		if(TABBY_STREAM)
			list(APPEND TABBY_REACH_FLAGS -DTABBY_REACH_STREAM)
		endif()
		if(TABBY_SONG)
			list(APPEND TABBY_REACH_FLAGS -DTABBY_REACH_SONG)
		endif()
		add_test(NAME reach
			COMMAND ${CMAKE_COMMAND} -E env CC=${CMAKE_C_COMPILER} NM=${CMAKE_NM}
				${TABBY_SH} ${PROJECT_SOURCE_DIR}/tools/check-reach.sh
				$<TARGET_FILE:tabby> ${TABBY_TEST_DIR}/reach ${TABBY_REACH_FLAGS})
	endif()
endif()

# ---------------------------------------------------------------------------------------------
# The sound back end for the Sandbox app framework (ports/sandbox/README.md), built when SANDBOX_DIR
# names the folder that holds the framework's include/sbx. The headers' SBX_PROFILE has to be the app's:
# set it for both, or leave it at the default in both.

tabby_path_setting(SANDBOX_DIR PATH "The Sandbox app framework's folder, for its headers; empty leaves its sound back end out")
set(TABBY_SANDBOX OFF)
if(SANDBOX_DIR)
	get_filename_component(TABBY_SANDBOX_DIR "${SANDBOX_DIR}" ABSOLUTE)
	if(NOT EXISTS "${TABBY_SANDBOX_DIR}/include/sbx/audio.h")
		message(FATAL_ERROR "tabby: there's no include/sbx/audio.h in SANDBOX_DIR (${SANDBOX_DIR})")
	endif()
	if(NOT TABBY_SFX OR NOT TABBY_DECODE)
		message(FATAL_ERROR "tabby: the Sandbox back end needs TABBY_SFX and TABBY_DECODE")
	endif()
	set(TABBY_SANDBOX ON)
	message(STATUS "tabby: the Sandbox back end (tabby::sbx) is built with the headers in ${TABBY_SANDBOX_DIR}/include")
	add_library(tabby-sbx STATIC ports/sandbox/tabby-sbx.c ports/sandbox/tabby-sbx-files.c)
	add_library(tabby::sbx ALIAS tabby-sbx)
	if(TABBY_SONG AND TABBY_PLAYER)
		target_sources(tabby-sbx PRIVATE ports/sandbox/tabby-sbx-songs.c)
	endif()
	set_target_properties(tabby-sbx PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF EXPORT_NAME sbx)
	target_include_directories(tabby-sbx PUBLIC
		$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/ports/sandbox>
		$<BUILD_INTERFACE:${TABBY_SANDBOX_DIR}/include>
		$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/tabby>)
	target_include_directories(tabby-sbx PRIVATE ${PROJECT_SOURCE_DIR}/src)
	target_link_libraries(tabby-sbx PUBLIC tabby)

	if(TABBY_BUILD_TESTS AND BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING
			AND TABBY_DECODE_WAV AND TABBY_DECODE_AU AND TABBY_DECODE_MP3 AND TABBY_DECODE_VORBIS
			AND TABBY_SONG AND TABBY_PLAYER)
		add_executable(tabby-sbx-test tests/sbx/sbx-test.c)
		set_target_properties(tabby-sbx-test PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
		target_link_libraries(tabby-sbx-test PRIVATE tabby-sbx)
		foreach(c load names volume_pan ramps params pitch loop loop_param fade release steal full formats memory blocks songs song_params song_fades song_rate song_ready song_files files soak)
			add_test(NAME sbx-${c} COMMAND tabby-sbx-test ${c})
		endforeach()
	endif()
else()
	message(STATUS "tabby: the Sandbox back end isn't built, since SANDBOX_DIR isn't set")
endif()

# ---------------------------------------------------------------------------------------------
# Install and the package config

if(TABBY_INSTALL)
	include(CMakePackageConfigHelpers)

	install(TARGETS tabby EXPORT tabbyTargets
		ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
		INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

	set(TABBY_PUBLIC_HEADERS include/tabby/config.h include/tabby/version.h)
	if(TABBY_AX)
		list(APPEND TABBY_PUBLIC_HEADERS include/tabby/ax.h)
	endif()
	if(TABBY_DECODE)
		list(APPEND TABBY_PUBLIC_HEADERS include/tabby/decode.h)
	endif()
	if(TABBY_SFX)
		list(APPEND TABBY_PUBLIC_HEADERS include/tabby/sfx.h include/tabby/asset.h)
	endif()
	if(TABBY_STREAM)
		list(APPEND TABBY_PUBLIC_HEADERS include/tabby/stream.h)
	endif()
	if(TABBY_SONG)
		list(APPEND TABBY_PUBLIC_HEADERS include/tabby/song.h include/tabby/edit.h)
	endif()
	if(TABBY_SONG AND TABBY_PLAYER)
		list(APPEND TABBY_PUBLIC_HEADERS include/tabby/asset.h include/tabby/player.h include/tabby/preview.h)
		list(REMOVE_DUPLICATES TABBY_PUBLIC_HEADERS)
	endif()
	if(TABBY_SANDBOX)
		install(TARGETS tabby-sbx EXPORT tabbyTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
		list(APPEND TABBY_PUBLIC_HEADERS ports/sandbox/tabby-sbx.h)
	endif()
	install(FILES ${TABBY_PUBLIC_HEADERS} DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/tabby)

	set(TABBY_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/tabby)
	install(EXPORT tabbyTargets NAMESPACE tabby:: DESTINATION ${TABBY_CMAKE_DIR})
	configure_package_config_file(cmake/tabbyConfig.cmake.in
		${PROJECT_BINARY_DIR}/tabbyConfig.cmake
		INSTALL_DESTINATION ${TABBY_CMAKE_DIR})
	# Before 1.0 a minor version can change the API.
	write_basic_package_version_file(${PROJECT_BINARY_DIR}/tabbyConfigVersion.cmake
		COMPATIBILITY SameMinorVersion)
	install(FILES ${PROJECT_BINARY_DIR}/tabbyConfig.cmake
		${PROJECT_BINARY_DIR}/tabbyConfigVersion.cmake
		DESTINATION ${TABBY_CMAKE_DIR})

	install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/tabby)
	if(TABBY_DECODE_MP3 AND TABBY_DECODE)
		install(FILES src/bundled/minimp3/LICENSE
			DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/tabby/minimp3)
	endif()
	if(TABBY_DECODE_VORBIS AND TABBY_DECODE)
		install(FILES src/bundled/stb_vorbis/LICENSE
			DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/tabby/stb_vorbis)
	endif()
	if(TABBY_DECODE_FLAC AND TABBY_DECODE)
		install(FILES src/bundled/dr_flac/LICENSE
			DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/tabby/dr_flac)
	endif()
endif()
