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
#ifdef __cplusplus
}
#endif

#endif // CONVERT_RGB_H