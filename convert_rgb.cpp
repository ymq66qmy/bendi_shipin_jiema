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
#include <condition_variable>
#include <future>
#ifdef _WIN32
#include <windows.h>
#include <crtdbg.h>
// 适配海思的UINT32类型
typedef unsigned int UINT32;
#endif

using namespace cv;

// ========== 核心配置优化：增大队列深度+开放配置 ==========
static const int MAX_QUEUE_SIZE = 6400;    // 从8→64，适配嵌入式高码率解码（可根据硬件调整）
static const double DEFAULT_FPS = 20.0;  // 默认帧率，适配你的需求
static std::atomic<double> g_target_fps{DEFAULT_FPS};// 最终使用的帧率（浮点型，保留精度）
static double g_fallback_fps = DEFAULT_FPS;// 兜底帧率（浮点型）
static std::atomic<bool> g_fps_inited = false; // 帧率是否已初始化

// ========== 最后一帧缓存（核心） ==========
static std::mutex g_last_frame_mtx;       // 保护最后一帧的互斥锁
static Mat g_last_bgr_frame;              // 保存最后一帧的BGR数据
static bool g_has_last_frame = false;     // 是否有可用的最后一帧
static bool g_window_created = false;     // 标记窗口是否已创建

// ========== 帧统计：丢帧/显示计数，排查问题核心 ==========
static std::mutex g_stat_mtx;
static uint64_t g_decode_frame_cnt = 0;   // 解码推帧总数（yuv_to_rgb被调用次数）
static uint64_t g_display_frame_cnt = 0;  // 实际显示帧总数
static uint64_t g_drop_frame_cnt = 0;     // 队列满丢弃帧总数

// ========== 线程安全帧数据 ==========
struct FrameData {
    std::vector<unsigned char> y_data;
    std::vector<unsigned char> u_data;
    std::vector<unsigned char> v_data;
    int width;
    int height;
    int y_stride;
    int uv_stride;
    std::chrono::steady_clock::time_point timestamp;

    FrameData(unsigned char* y, unsigned char* u, unsigned char* v, int w, int h, int ys, int uvs)
            : width(w), height(h), y_stride(ys), uv_stride(uvs), timestamp(std::chrono::steady_clock::now()) {
        y_data.resize(ys * h);
        u_data.resize(uvs * h/2);
        v_data.resize(uvs * h/2);
        memcpy(y_data.data(), y, ys * h);
        memcpy(u_data.data(), u, uvs * h/2);
        memcpy(v_data.data(), v, uvs * h/2);
    }
};

// ========== 全局线程安全变量 ==========
static std::mutex g_queue_mtx;
static std::condition_variable g_cv;
static std::queue<std::shared_ptr<FrameData>> g_frame_queue;
static std::atomic<bool> g_running = false;
static std::thread g_worker_thread;

// ========== Debug断言禁用 + 防abort弹窗 ==========
#ifdef _DEBUG
void disable_debug_assert() {
    cv::setNumThreads(1);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDOUT);
    _set_abort_behavior(0, _WRITE_ABORT_MSG);
}
#endif

// ========== 手动设置兜底帧率（支持浮点型） ==========
void set_fallback_fps(double fps) {
    if (fps > 0 && fps <= 1000) {
        g_fallback_fps = fps;
        printf("[INFO] 设置兜底帧率：%.2f fps\n", fps);
        if (!g_fps_inited) {
            g_target_fps = fps;
        }
    }
}

// ========== 重置帧统计（可选，播放新视频时调用） ==========
void reset_frame_stat() {
    std::lock_guard<std::mutex> lock(g_stat_mtx);
    g_decode_frame_cnt = 0;
    g_display_frame_cnt = 0;
    g_drop_frame_cnt = 0;
    printf("[INFO] 帧统计已重置\n");
}

// ========== 打印帧统计（核心：查看丢帧情况） ==========
void print_frame_stat() {
    std::lock_guard<std::mutex> lock(g_stat_mtx);
    double drop_rate = g_decode_frame_cnt == 0 ? 0.0 : (double)g_drop_frame_cnt / g_decode_frame_cnt * 100.0;
    printf("[STAT] 解码帧：%llu | 显示帧：%llu | 丢弃帧：%llu | 丢帧率：%.2f%%\n",
           g_decode_frame_cnt, g_display_frame_cnt, g_drop_frame_cnt, drop_rate);
}

// ========== 稳帧工作线程（最终版：队列+帧率+统计三修复） ==========
void worker_thread() {
    // 创建窗口并标记
    namedWindow("YUV Decode (FPS Align)", WINDOW_NORMAL | WINDOW_KEEPRATIO);
    g_window_created = true;

    // 整数型微秒计算帧间隔（兼容MSVC 14.50）
    uint64_t frame_interval_us = static_cast<uint64_t>(1000000.0 / g_target_fps);
    std::chrono::steady_clock::time_point last_frame_time;
    bool is_first_frame = true;

    for (;;) {
        // 用户中途手动关闭了窗口：不再继续显示
        if (g_window_created && getWindowProperty("YUV Decode (FPS Align)", WND_PROP_VISIBLE) < 1.0) {
            g_window_created = false;
            break;
        }

        // 实时更新帧间隔（适配动态修改的帧率）
        frame_interval_us = static_cast<uint64_t>(1000000.0 / g_target_fps);

        std::shared_ptr<FrameData> frame = nullptr;
        Mat current_bgr_frame;
        bool has_new_frame = false;

        // 等待队列有数据（等待时间=帧间隔/2，减少空等，适配高帧率）
        std::unique_lock<std::mutex> lock(g_queue_mtx);
        bool has_data = g_cv.wait_for(lock, std::chrono::microseconds(frame_interval_us/2), [&]() {
            return !g_frame_queue.empty() || !g_running;
        });

        if (!g_running && g_frame_queue.empty()) break;

        // 1. 有新数据：取出并转换为BGR
        if (has_data && !g_frame_queue.empty()) {
            frame = g_frame_queue.front();
            g_frame_queue.pop();
            lock.unlock();

            // YUV→BGR转换（原有逻辑不变，保证效率）
            Mat bgr_mat(frame->height, frame->width, CV_8UC3);
            int uv_w = frame->width / 2;
            int uv_h = frame->height / 2;
            int i, j;
            unsigned char* y_row;
            unsigned char* u_row;
            unsigned char* v_row;
            unsigned char* bgr_row;

            for (i = 0; i < frame->height; i++) {
                int uv_i = i / 2;
                y_row = frame->y_data.data() + i * frame->y_stride;
                u_row = frame->u_data.data() + uv_i * frame->uv_stride;
                v_row = frame->v_data.data() + uv_i * frame->uv_stride;
                bgr_row = bgr_mat.data + i * frame->width * 3;

                // 8像素批量处理（高效转换）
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

            current_bgr_frame = bgr_mat.clone();
            // 更新最后一帧缓存
            std::lock_guard<std::mutex> last_frame_lock(g_last_frame_mtx);
            g_last_bgr_frame = current_bgr_frame.clone();
            g_has_last_frame = true;
            has_new_frame = true;

            // 统计：显示帧+1
            std::lock_guard<std::mutex> stat_lock(g_stat_mtx);
            g_display_frame_cnt++;
        } else {
            // 2. 无新数据：使用最后一帧
            lock.unlock();
            std::lock_guard<std::mutex> last_frame_lock(g_last_frame_mtx);
            if (g_has_last_frame) {
                current_bgr_frame = g_last_bgr_frame.clone();
            } else {
                // 无任何帧时，显示黑色画面
                current_bgr_frame = Mat(720, 1280, CV_8UC3, Scalar(0, 0, 0));
            }
        }

        // 统一显示逻辑（无论是否有新数据，都按帧率显示）
        if (!current_bgr_frame.empty()) {
            Mat display_mat;
            resize(current_bgr_frame, display_mat, Size(current_bgr_frame.cols/2, current_bgr_frame.rows/2), 0, 0, INTER_NEAREST);
            resizeWindow("YUV Decode (FPS Align)", display_mat.cols, display_mat.rows);
            imshow("YUV Decode (FPS Align)", display_mat);
        }

        // 精准帧率控制（整数型微秒，兼容MSVC，无累计误差）
        if (has_new_frame || g_has_last_frame) {
            auto now = std::chrono::steady_clock::now();
            if (is_first_frame) {
                last_frame_time = now;
                is_first_frame = false;
            } else {
                auto expected_time = last_frame_time + std::chrono::microseconds(frame_interval_us);
                if (now < expected_time) {
                    std::this_thread::sleep_until(expected_time);
                    last_frame_time = expected_time;
                } else {
                    last_frame_time = now;
                }
            }
        }

        waitKey(1); // 保证窗口响应
    }

    // 正常播放时主循环已保留最后一帧；退出时不再访问已关闭的窗口。
    if (g_window_created) {
        destroyAllWindows();
        g_window_created = false;
    }

    // 清理最后一帧缓存
    std::lock_guard<std::mutex> last_frame_lock(g_last_frame_mtx);
    g_last_bgr_frame.release();
    g_has_last_frame = false;
}

// ========== 线程入口：线程函数中不能让异常逃逸，否则 std::terminate ==========
static void worker_thread_entry() {
    try {
        worker_thread();
    } catch (const std::exception& e) {
        fprintf(stderr, "[ERROR] 显示线程异常退出: %s\n", e.what());
        fflush(stderr);
    } catch (...) {
        fprintf(stderr, "[ERROR] 显示线程异常退出(未知异常)\n");
    }
    g_running = false;
    g_window_created = false;
}

// ========== 核心转换函数（优化丢帧策略+统计解码帧） ==========
void yuv_to_rgb(
        unsigned char* y_data,
        unsigned char* u_data,
        unsigned char* v_data,
        int width,
        int height,
        int y_stride,
        int uv_stride,
        int bit_depth,
        double fps,
        const char* reserved_param
) {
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

    // 实时更新目标帧率（即使已初始化）
    if (fps > 0 && fps <= 1000) {
        g_target_fps = fps;
        if (!g_fps_inited) {
            printf("[INFO] 从海思解码获取帧率：%.2f fps\n", fps);
            g_fps_inited = true;
        }
    } else if (!g_fps_inited) {
        g_target_fps = g_fallback_fps;
        printf("[INFO] 无有效解码帧率，使用兜底帧率：%.2f fps\n", g_fallback_fps);
        g_fps_inited = true;
    }

    if (!g_worker_thread.joinable()) {
        g_running = true;
        g_worker_thread = std::thread(worker_thread_entry);
    } else if (!g_running) {
        return;
    }

    // 统计：解码帧+1
    std::lock_guard<std::mutex> stat_lock(g_stat_mtx);
    g_decode_frame_cnt++;

    // 优化丢帧策略：队列满时只丢最旧的一帧，而非循环丢（减少丢帧量）
    std::lock_guard<std::mutex> lock(g_queue_mtx);
    if (g_frame_queue.size() >= MAX_QUEUE_SIZE) {
        g_frame_queue.pop();
        g_drop_frame_cnt++;
        // 每丢100帧打印一次日志，避免刷屏
        if (g_drop_frame_cnt % 100 == 0) {
            printf("[WARN] 队列满（%d帧），已丢弃%llu帧！建议检查解码/显示帧率匹配性\n", MAX_QUEUE_SIZE, g_drop_frame_cnt);
        }
    }

    auto frame = std::make_shared<FrameData>(y_data, u_data, v_data, width, height, y_stride, uv_stride);
    g_frame_queue.push(frame);
    g_cv.notify_one();
}

// ========== 查询窗口是否仍然打开 ==========
int is_yuv_window_open() {
    // 窗口由显示线程查询；这里也覆盖线程已启动、窗口尚未创建的阶段。
    return g_running ? 1 : 0;
}

// ========== 手动关闭窗口接口 ==========
void close_yuv_window() {
    cleanup_yuv();
}

// ========== 清理函数（保留最后一帧逻辑） ==========
void cleanup_yuv() {
    printf("[INFO] 开始清理显示线程...\n");
    g_running = false;
    g_cv.notify_one();

    if (g_worker_thread.joinable()) {
        if (std::this_thread::get_id() != g_worker_thread.get_id()) {
            g_worker_thread.join();
        }
    }

    // 清空帧队列
    std::lock_guard<std::mutex> lock(g_queue_mtx);
    while (!g_frame_queue.empty()) {
        g_frame_queue.pop();
    }

    g_fps_inited = false;
    printf("[INFO] 线程清理完成\n");
}

#ifdef _WIN32
BOOL APIENTRY DllMain(HMODULE hModule, DWORD  ul_reason_for_call, LPVOID lpReserved) {
    switch (ul_reason_for_call) {
        case DLL_PROCESS_ATTACH:
#ifdef _DEBUG
            disable_debug_assert();
#endif
            break;
        case DLL_PROCESS_DETACH:
            close_yuv_window();
            cleanup_yuv();
            break;
        default:
            break;
    }
    return TRUE;
}
#endif