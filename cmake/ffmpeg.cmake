set(package ffmpeg-n8.1.4-49-gaa9f7a5289-win64-lgpl-shared-8.1)
set(ffmpeg_cache "${CMAKE_SOURCE_DIR}/build-ffmpeg")
set(ffmpeg_default "${ffmpeg_cache}/${package}")
foreach(local_sdk "${CMAKE_SOURCE_DIR}/Windows/ffmpeg" "${ffmpeg_cache}")
    if(EXISTS "${local_sdk}/include/libavcodec/avcodec.h" AND EXISTS "${local_sdk}/bin/avcodec-62.dll")
        set(ffmpeg_default "${local_sdk}")
        break()
    endif()
endforeach()
set(FFMPEG_ROOT "${ffmpeg_default}" CACHE PATH "FFmpeg shared development package")
if(FFMPEG_ROOT STREQUAL "${ffmpeg_cache}" AND NOT EXISTS "${FFMPEG_ROOT}/include/libavcodec/avcodec.h")
    # Older build trees cached the unversioned default path.
    set(FFMPEG_ROOT "${ffmpeg_default}")
endif()
if(NOT EXISTS "${FFMPEG_ROOT}/include/libavcodec/avcodec.h")
    if(NOT FFMPEG_ROOT STREQUAL "${ffmpeg_cache}/${package}")
        message(FATAL_ERROR "Invalid FFMPEG_ROOT. Use a shared development package or set WITH_FFMPEG=OFF.")
    endif()
    # Pinned win64 LGPL shared build. A local FFMPEG_ROOT also works offline.
    set(url "https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2026-12-27-12-42/${package}.zip")
    set(archive "${CMAKE_BINARY_DIR}/ffmpeg.zip")
    message(STATUS "Downloading FFmpeg shared libraries (win64)")
    file(DOWNLOAD "${url}" "${archive}" TLS_VERIFY ON SHOW_PROGRESS
         EXPECTED_HASH SHA256=aa0866a71d5569ad691dd35e5cbd1bf593ac4426309e103c37f980ecb066818c)
    # Extract only the runtime DLLs, public decoder headers and license.
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${ffmpeg_cache}"
        PATTERNS "${package}/include/libavcodec/*.h" "${package}/include/libavutil/*.h"
                 "${package}/bin/avcodec-62.dll" "${package}/bin/avutil-60.dll"
                 "${package}/bin/swresample-6.dll" "${package}/LICENSE.txt")
    file(REMOVE "${archive}")
endif()

target_sources(hevc PRIVATE src/ffmpeg_decoder.cpp src/gpu.cpp)
target_link_libraries(hevc PUBLIC d3d11 dxgi dxguid)
target_compile_definitions(hevc PUBLIC WITH_FFMPEG=1)
target_include_directories(hevc SYSTEM PRIVATE "${FFMPEG_ROOT}/include")
# Load the optional backend only on demand. Isolate its binaries from HiSi.
set(runtime)
foreach(lib avcodec avutil swresample)
    file(GLOB dll "${FFMPEG_ROOT}/bin/${lib}-*.dll")
    if(NOT dll)
        message(FATAL_ERROR "Missing FFmpeg runtime: ${lib}")
    endif()
    list(APPEND runtime ${dll})
endforeach()
if(EXISTS "${FFMPEG_ROOT}/LICENSE.txt")
    list(APPEND runtime "${FFMPEG_ROOT}/LICENSE.txt")
endif()
add_custom_command(TARGET decoder_runtime POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${runtime_dir}/ffmpeg"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${runtime} "${runtime_dir}/ffmpeg"
    VERBATIM)
