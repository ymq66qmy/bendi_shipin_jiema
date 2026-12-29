#ifndef CONVERT_RGB_H
#define CONVERT_RGB_H
// 导出宏定义（适配Windows）
#ifdef _WIN32
#define EXPORT_API __declspec(dllexport)
#else
#define EXPORT_API __attribute__((visibility("default")))
#endif
// 让C代码能调用C++函数的关键：extern "C"
#ifdef __cplusplus
extern "C" {
#endif

// 适配你的10bit YUV转8bit RGB（关键：处理10bit转8bit）
void yuv_to_rgb(
        unsigned char* y_data,    // Y分量数据
        unsigned char* u_data,    // U分量数据
        unsigned char* v_data,    // V分量数据
        int width,                // 解码宽度
        int height,               // 解码高度
        int y_stride,             // Y分量步长
        int uv_stride,            // UV分量步长
        int bit_depth,            // 位深（10bit/8bit）
        double  fps, // 改为UINT32，贴合海思的整型帧率字段
        const char* output_path   // 输出RGB图片路径
);

// 停止显示线程并释放资源。程序退出前必须调用，否则显示线程随静态对象一起析构会触发 std::terminate
void cleanup_yuv(void);
// 手动关闭显示窗口
void close_yuv_window(void);
// 设置解码器未提供有效帧率时的兜底帧率
void set_fallback_fps(double fps);
// 打印 解码帧/显示帧/丢弃帧 统计
void print_frame_stat(void);
// 返回 1 表示显示窗口仍然打开（窗口在第一帧到来时才创建）
int is_yuv_window_open(void);
// 清零帧统计
void reset_frame_stat(void);

#ifdef __cplusplus
}
#endif

#endif // CONVERT_RGB_H