# Pinned win64 LGPL shared build. A local FFMPEG_ROOT also works offline.
set(package ffmpeg-n8.1.4-49-gaa9f7a5289-win64-lgpl-shared-8.1)
set(url "https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/download/autobuild-2026-12-27-12-42/${package}.zip")
set(archive "${CMAKE_BINARY_DIR}/ffmpeg.zip")
message(STATUS "Downloading FFmpeg shared libraries (win64)")
file(DOWNLOAD "${url}" "${archive}" TLS_VERIFY ON SHOW_PROGRESS
     EXPECTED_HASH SHA256=aa0866a71d5569ad691dd35e5cbd1bf593ac4426309e103c37f980ecb066818c)
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${CMAKE_BINARY_DIR}/ffmpeg")
file(COPY "${CMAKE_BINARY_DIR}/ffmpeg/${package}/" DESTINATION "${FFMPEG_ROOT}")
