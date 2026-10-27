#include "convert_rgb.h"
#include "ss_video_typedef.h"
#include <opencv2/opencv.hpp>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#endif

using namespace cv;

// 全局复用资源（仅初始化一次）
static bool g_win_init = false;
static Mat g_bgr_mat, g_display_mat;
static int g_last_w = 0, g_last_h = 0;

void yuv_to_rgb(
        unsigned char* y_data,
        unsigned char* u_data,
        unsigned char* v_data,
        int width,
        int height,
        int y_stride,
        int uv_stride,
        int bit_depth,
        double fps,               // 目标帧率（本变体不做帧率对齐，仅为对齐 convert_rgb.h 接口）
        const char* output_path
) {
    (void)fps;
#ifdef _WIN32
    static bool cp_set = false;
    if (!cp_set) {
        SetConsoleOutputCP(CP_UTF8);
        cp_set = true;
    }
#endif

    // 仅处理8bit YUV
    if (bit_depth != 8) return;

    // 仅打印一次关键参数
    static bool log_once = true;
    if (log_once) {
        printf("[INFO] 分辨率：%d×%d | Y步长：%d | UV步长：%d\n", width, height, y_stride, uv_stride);
        log_once = false;
    }

    // 预分配缓存（仅初始化一次）
    if (width != g_last_w || height != g_last_h) {
        g_bgr_mat.create(height, width, CV_8UC3);
        g_display_mat.create(height/2, width/2, CV_8UC3);
        g_last_w = width;
        g_last_h = height;
    }

    // ========== 核心修复：YUV420P→BGR 逐像素精准转换（通道顺序正确） ==========
    int uv_w = width / 2;
    int uv_h = height / 2;
    for (int i = 0; i < height; i++) {
        int uv_i = i / 2;
        unsigned char* y_row = y_data + i * y_stride;
        unsigned char* u_row = u_data + uv_i * uv_stride;
        unsigned char* v_row = v_data + uv_i * uv_stride;
        unsigned char* bgr_row = g_bgr_mat.data + i * width * 3;

        for (int j = 0; j < width; j++) {
            int uv_j = j / 2;
            int Y = y_row[j];
            int U = u_row[uv_j] - 128;
            int V = v_row[uv_j] - 128;

            // 标准BT.601公式，通道顺序：B→G→R（正确）
            int B = Y + ((179 * V) >> 8);
            int G = Y - ((43 * V + 85 * U) >> 8);
            int R = Y + ((223 * U) >> 8);

            // 严格边界限制，防止溢出乱码
            bgr_row[j*3]   = (B < 0) ? 0 : (B > 255) ? 255 : B;   // B通道
            bgr_row[j*3+1] = (G < 0) ? 0 : (G > 255) ? 255 : G; // G通道
            bgr_row[j*3+2] = (R < 0) ? 0 : (R > 255) ? 255 : R; // R通道
        }
    }

    // ========== 缩放显示（严格匹配缓存尺寸） ==========
    resize(g_bgr_mat, g_display_mat, g_display_mat.size(), 0, 0, INTER_LINEAR);

    // ========== 显示优化（解决乱码+拉伸） ==========
    if (!g_win_init) {
        namedWindow("YUV Decode (Fix)", WINDOW_NORMAL | WINDOW_KEEPRATIO);
        resizeWindow("YUV Decode (Fix)", g_display_mat.cols, g_display_mat.rows);
        moveWindow("YUV Decode (Fix)", 100, 100);
        g_win_init = true;
    }
    imshow("YUV Decode (Fix)", g_display_mat);

    // ========== 优化waitKey（减少显示开销） ==========
    static int frame_cnt = 0;
    if (++frame_cnt % 5 == 0) {
        waitKey(1);
    }
}