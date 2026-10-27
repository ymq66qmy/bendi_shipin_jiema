#include "convert_rgb.h"
#include "ss_video_typedef.h"
#include <opencv2/opencv.hpp>
#include <cstdio>
#include <cstring>
// Windows 下设置控制台编码为 UTF-8
#ifdef _WIN32
#include <windows.h>
#endif
using namespace cv;

// 新增：按比例缩放到屏幕可显示的大小（保持宽高比）
void resize_to_screen(Mat& src, Mat& dst, int max_display_width = 1920, int max_display_height = 1080) {
    int src_w = src.cols;
    int src_h = src.rows;

    // 如果原始尺寸小于最大显示尺寸，直接拷贝（不缩放）
    if (src_w <= max_display_width && src_h <= max_display_height) {
        dst = src.clone();
        return;
    }

    // 计算缩放比例（取较小值，保证完整显示且比例不变）
    float scale_w = (float)max_display_width / src_w;
    float scale_h = (float)max_display_height / src_h;
    float scale = min(scale_w, scale_h);

    // 计算缩放后的尺寸
    int dst_w = static_cast<int>(src_w * scale);
    int dst_h = static_cast<int>(src_h * scale);

    // 按比例缩放（线性插值保证画质）
    resize(src, dst, Size(dst_w, dst_h), 0, 0, INTER_LINEAR);
    printf("画面缩放：%d×%d → %d×%d (缩放比例: %.2f)\n", src_w, src_h, dst_w, dst_h, scale);
}

void yuv_to_rgb(
        unsigned char* y_data,
        unsigned char* u_data,
        unsigned char* v_data,
        int width,
        int height,
        int y_stride,
        int uv_stride,
        int bit_depth,
        double fps,               // 目标帧率（本变体为同步显示，不做帧率对齐）
        const char* output_path
) {
    (void)fps;

#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    // 调试信息
    printf("=== Frame Info ===\n");
    printf("原始分辨率: %d × %d, 位深: %d\n", width, height, bit_depth);
    //printf("Y步长: %d, UV步长: %d\n", y_stride, uv_stride);

    // 1. 计算UV分量尺寸（YUV420固定格式）
    int uv_w = width / 2;
    int uv_h = height / 2;

    // 2. 直接创建Mat指向原始数据（避免memcpy拷贝，杜绝越界）
    Mat y_mat(height, width, CV_8UC1, y_data, y_stride);
    Mat u_mat(uv_h, uv_w, CV_8UC1, u_data, uv_stride);
    Mat v_mat(uv_h, uv_w, CV_8UC1, v_data, uv_stride);

    // 3. 缩放UV分量到和Y分量同尺寸（保持原始分辨率）
    Mat u_mat_scaled, v_mat_scaled;
    resize(u_mat, u_mat_scaled, Size(width, height), 0, 0, INTER_NEAREST); // 用最近邻插值，避免模糊
    resize(v_mat, v_mat_scaled, Size(width, height), 0, 0, INTER_NEAREST);

    // 4. 合并Y/U/V通道为3通道矩阵
    Mat yuv_3c;
    Mat channels[] = {y_mat, u_mat_scaled, v_mat_scaled};
    merge(channels, 3, yuv_3c);

    // 5. YUV转BGR（保持原始分辨率）
    Mat bgr_mat;
    cvtColor(yuv_3c, bgr_mat, COLOR_YCrCb2BGR);

    // 6. 保存图片（原始分辨率，无缩放）
//    if (output_path && strlen(output_path) > 0) {
//        imwrite(output_path, bgr_mat);
//        printf("成功保存原始分辨率图片到: %s\n", output_path);
//    }

    // 7. 按比例缩放显示（核心修改：替换原有的原始尺寸显示）
    Mat display_mat;
    // 自定义最大显示尺寸（可根据屏幕调整，比如改为1280,720）
    resize_to_screen(bgr_mat, display_mat, 1920, 1080);

    // 显示窗口（适配缩放后的尺寸，保持比例）
    const char* win_name = "Decoded RGB (按比例缩放)";
    namedWindow(win_name, WINDOW_NORMAL); // 允许手动调整
    imshow(win_name, display_mat);
    waitKey(1); // 非阻塞显示，保证解码流程不中断

    // 8. 释放资源（新增display_mat的释放）
    y_mat.release();
    u_mat.release();
    v_mat.release();
    u_mat_scaled.release();
    v_mat_scaled.release();
    yuv_3c.release();
    bgr_mat.release();
    display_mat.release();
}