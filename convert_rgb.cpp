#include "convert_rgb.h"
#include "ss_video_typedef.h"
#include <opencv2/opencv.hpp>
#include <cstdio>
#include <cstring>
#include <thread>
#include <mutex>
#include <queue>
#include <atomic>
#include <memory>
#include <chrono>
#ifdef _WIN32
#include <windows.h>
#include <crtdbg.h>
#endif

using namespace cv;

// ========== 线程安全的帧数据（智能指针管理） ==========
struct FrameData {
    std::vector<unsigned char> y_data;
    std::vector<unsigned char> u_data;
    std::vector<unsigned char> v_data;
    int width;
    int height;
    int y_stride;
    int uv_stride;

    FrameData(unsigned char* y, unsigned char* u, unsigned char* v, int w, int h, int ys, int uvs)
            : width(w), height(h), y_stride(ys), uv_stride(uvs) {
        // 用vector自动管理内存，避免手动free
        y_data.resize(ys * h);
        u_data.resize(uvs * h/2);
        v_data.resize(uvs * h/2);
        memcpy(y_data.data(), y, ys * h);
        memcpy(u_data.data(), u, uvs * h/2);
        memcpy(v_data.data(), v, uvs * h/2);
    }
};

// ========== 全局变量（线程安全） ==========
static std::mutex g_queue_mtx;
static std::queue<std::shared_ptr<FrameData>> g_frame_queue;
static std::atomic<bool> g_running = false;
static std::thread g_worker_thread;
static const int MAX_QUEUE_SIZE = 5; // 限制队列长度，防止内存暴涨

// ========== Debug模式下的断言禁用 ==========
#ifdef _DEBUG
void disable_debug_assert() {
    // 禁用OpenCV内部多线程，消除冲突
    cv::setNumThreads(1);
    // 禁用CRT断言弹窗，仅输出到控制台
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDOUT);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDOUT);
}
#endif

// ========== 工作线程（转换+显示） ==========
void worker_thread() {
    namedWindow("YUV Decode (MultiThread-Stable)", WINDOW_NORMAL | WINDOW_KEEPRATIO);

    while (g_running) {
        std::shared_ptr<FrameData> frame = nullptr;

        // 线程安全取帧
        {
            std::lock_guard<std::mutex> lock(g_queue_mtx);
            if (!g_frame_queue.empty()) {
                frame = g_frame_queue.front();
                g_frame_queue.pop();
            }
        }

        if (frame) {
            // YUV→BGR转换（8像素批量处理，性能拉满）
            Mat bgr_mat(frame->height, frame->width, CV_8UC3);
            int uv_w = frame->width / 2;
            int uv_h = frame->height / 2;
            register int i, j;
            register unsigned char* y_row;
            register unsigned char* u_row;
            register unsigned char* v_row;
            register unsigned char* bgr_row;

            for (i = 0; i < frame->height; i++) {
                int uv_i = i / 2;
                y_row = frame->y_data.data() + i * frame->y_stride;
                u_row = frame->u_data.data() + uv_i * frame->uv_stride;
                v_row = frame->v_data.data() + uv_i * frame->uv_stride;
                bgr_row = bgr_mat.data + i * frame->width * 3;

                // 8像素批量处理
                j = 0;
                for (; j < frame->width - 7; j += 8) {
                    int uv_j = j / 2;
                    int Y1 = y_row[j],  Y2 = y_row[j+1],  Y3 = y_row[j+2],  Y4 = y_row[j+3];
                    int Y5 = y_row[j+4], Y6 = y_row[j+5], Y7 = y_row[j+6], Y8 = y_row[j+7];
                    int U1 = u_row[uv_j] - 128, U2 = u_row[uv_j+1] - 128, U3 = u_row[uv_j+2] - 128, U4 = u_row[uv_j+3] - 128;
                    int V1 = v_row[uv_j] - 128, V2 = v_row[uv_j+1] - 128, V3 = v_row[uv_j+2] - 128, V4 = v_row[uv_j+3] - 128;

                    bgr_row[j*3]   = Y1 + ((179 * V1) >> 8); bgr_row[j*3+1] = Y1 - ((43 * V1 + 85 * U1) >> 8); bgr_row[j*3+2] = Y1 + ((223 * U1) >> 8);
                    bgr_row[(j+1)*3] = Y2 + ((179 * V1) >> 8); bgr_row[(j+1)*3+1] = Y2 - ((43 * V1 + 85 * U1) >> 8); bgr_row[(j+1)*3+2] = Y2 + ((223 * U1) >> 8);
                    bgr_row[(j+2)*3] = Y3 + ((179 * V2) >> 8); bgr_row[(j+2)*3+1] = Y3 - ((43 * V2 + 85 * U2) >> 8); bgr_row[(j+2)*3+2] = Y3 + ((223 * U2) >> 8);
                    bgr_row[(j+3)*3] = Y4 + ((179 * V2) >> 8); bgr_row[(j+3)*3+1] = Y4 - ((43 * V2 + 85 * U2) >> 8); bgr_row[(j+3)*3+2] = Y4 + ((223 * U2) >> 8);
                    bgr_row[(j+4)*3] = Y5 + ((179 * V3) >> 8); bgr_row[(j+4)*3+1] = Y5 - ((43 * V3 + 85 * U3) >> 8); bgr_row[(j+4)*3+2] = Y5 + ((223 * U3) >> 8);
                    bgr_row[(j+5)*3] = Y6 + ((179 * V3) >> 8); bgr_row[(j+5)*3+1] = Y6 - ((43 * V3 + 85 * U3) >> 8); bgr_row[(j+5)*3+2] = Y6 + ((223 * U3) >> 8);
                    bgr_row[(j+6)*3] = Y7 + ((179 * V4) >> 8); bgr_row[(j+6)*3+1] = Y7 - ((43 * V4 + 85 * U4) >> 8); bgr_row[(j+6)*3+2] = Y7 + ((223 * U4) >> 8);
                    bgr_row[(j+7)*3] = Y8 + ((179 * V4) >> 8); bgr_row[(j+7)*3+1] = Y8 - ((43 * V4 + 85 * U4) >> 8); bgr_row[(j+7)*3+2] = Y8 + ((223 * U4) >> 8);
                }
                // 处理剩余像素
                for (; j < frame->width; j++) {
                    int uv_j = j / 2;
                    int Y = y_row[j], U = u_row[uv_j] - 128, V = v_row[uv_j] - 128;
                    bgr_row[j*3] = Y + ((179 * V) >> 8);
                    bgr_row[j*3+1] = Y - ((43 * V + 85 * U) >> 8);
                    bgr_row[j*3+2] = Y + ((223 * U) >> 8);
                }
            }

            // 缩放+实时显示
            Mat display_mat;
            resize(bgr_mat, display_mat, Size(frame->width/2, frame->height/2), 0, 0, INTER_NEAREST);
            resizeWindow("YUV Decode (MultiThread-Stable)", display_mat.cols, display_mat.rows);
            imshow("YUV Decode (MultiThread-Stable)", display_mat);
            waitKey(1);
        } else {
            // 队列为空时短暂休眠，减少CPU空转
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }

    destroyAllWindows();
}

// ========== 核心函数 ==========
void yuv_to_rgb(
        unsigned char* y_data,
        unsigned char* u_data,
        unsigned char* v_data,
        int width,
        int height,
        int y_stride,
        int uv_stride,
        int bit_depth,
        double fps,               // 目标帧率（本变体按解码速度自由显示，不做帧率对齐）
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

#ifdef _DEBUG
    static bool debug_init = false;
    if (!debug_init) {
        disable_debug_assert();
        debug_init = true;
    }
#endif

    if (bit_depth != 8) return;

    // 初始化线程（仅一次）
    if (!g_running) {
        g_running = true;
        g_worker_thread = std::thread(worker_thread);
    }

    // 限制队列长度，防止内存暴涨
    std::lock_guard<std::mutex> lock(g_queue_mtx);
    if (g_frame_queue.size() >= MAX_QUEUE_SIZE) {
        // 队列满时丢弃最旧帧，避免阻塞解码线程
        g_frame_queue.pop();
    }

    // 智能指针创建帧数据，自动管理内存
    auto frame = std::make_shared<FrameData>(y_data, u_data, v_data, width, height, y_stride, uv_stride);
    g_frame_queue.push(frame);
}

// ========== 安全清理函数（必须调用！） ==========
void cleanup_yuv() {
    g_running = false;
    // 等待线程退出
    if (g_worker_thread.joinable()) {
        g_worker_thread.join();
    }
    // 清空队列
    std::lock_guard<std::mutex> lock(g_queue_mtx);
    while (!g_frame_queue.empty()) {
        g_frame_queue.pop();
    }
}

// ========== 程序退出时自动清理（可选） ==========
#ifdef _WIN32
BOOL APIENTRY DllMain(HMODULE hModule, DWORD  ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        cleanup_yuv();
    }
    return TRUE;
}
#endif