cmake_minimum_required(VERSION 3.28)
project(msvcexplme C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
include_directories(${PROJECT_SOURCE_DIR}/Windows/10bit_version/include)


link_directories(${PROJECT_SOURCE_DIR}/Windows/10bit_version/Library/x64/dll)
#set(OpenCV_DIR "E:/opencv/opencv/build/x64/vc16/lib")
find_package(OpenCV REQUIRED)
# 包含OpenCV的头文件
include_directories(${OpenCV_INCLUDE_DIRS})
#打印调试信息
MESSAGE(STATUS "Project: ${PROJECT_NAME}")
MESSAGE(STATUS "OpenCV library status:")
MESSAGE(STATUS "    version: ${OpenCV_VERSION}")
MESSAGE(STATUS "    libraries: ${OpenCV_LIBS}")
MESSAGE(STATUS "    include path: ${OpenCV_INCLUDE_DIRS}")
add_executable(msvcexplme main.c
        convert_rgb.cpp
        )

target_link_libraries(msvcexplme SS_H265dec_Win64D
        ${OpenCV_LIBS} )
#target_link_libraries(msvcexplme "${PROJECT_SOURCE_DIR}/Windows/10bit_version/Library/x64/dll/SS_H265dec_Win64D.lib")
configure_file(
        ${PROJECT_SOURCE_DIR}/Windows/10bit_version/Library/x64/dll/SS_H265dec_Win64D.dll
        ${CMAKE_BINARY_DIR}/SS_H265dec_Win64D.dll
        COPYONLY
)
## 编译为共享库（DLL）
#add_library(msvcexplme_dll SHARED
#        main.c
#        convert_rgb.cpp
#)
#
## 链接依赖库
#target_link_libraries(msvcexplme_dll
#        SS_H265dec_Win64D  # H265解码器库
#        ${OpenCV_LIBS}     # OpenCV库
#)
## 设置输出名称和后缀
## 输出配置：去掉lib前缀，强制.dll后缀
#set_target_properties(msvcexplme_dll PROPERTIES
#        PREFIX ""
#        SUFFIX ".dll"
#        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/
#)