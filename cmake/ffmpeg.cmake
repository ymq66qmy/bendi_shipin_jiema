set(FFMPEG_ROOT "${CMAKE_SOURCE_DIR}/build-ffmpeg" CACHE PATH "FFmpeg shared development package")
if(NOT EXISTS "${FFMPEG_ROOT}/include/libavcodec/avcodec.h")
    if(NOT FFMPEG_ROOT STREQUAL "${CMAKE_SOURCE_DIR}/build-ffmpeg")
        message(FATAL_ERROR "Invalid FFMPEG_ROOT. Use a shared development package or set WITH_FFMPEG=OFF.")
    endif()
    # Pinned win64 LGPL shared build. A local FFMPEG_ROOT also works offline.
    set(package ffmpeg-n8.1.4-49-gaa9f7a5289-win64-lgpl-shared-8.1)
    set(url "https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2026-12-27-12-42/${package}.zip")
    set(archive "${CMAKE_BINARY_DIR}/ffmpeg.zip")
    message(STATUS "Downloading FFmpeg shared libraries (win64)")
    file(DOWNLOAD "${url}" "${archive}" TLS_VERIFY ON SHOW_PROGRESS
         EXPECTED_HASH SHA256=aa0866a71d5569ad691dd35e5cbd1bf593ac4426309e103c37f980ecb066818c)
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${CMAKE_BINARY_DIR}/ffmpeg")
    file(COPY "${CMAKE_BINARY_DIR}/ffmpeg/${package}/" DESTINATION "${FFMPEG_ROOT}")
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
add_custom_command(TARGET hevc POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:hevc>/ffmpeg"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${runtime} "$<TARGET_FILE_DIR:hevc>/ffmpeg"
    VERBATIM)
