# 从网络数据到播放器画面

```text
TCP / UDP        →  net::capture
                 →  net::ProtocolParser       默认 HVS1 / HVS2
                 →  video::EncodedFrame       每个单元显示一张图像
                 →  net::Receiver + FrameBuffer
                 →  video::LiveDecoder        换流、缺帧、等待独立关键帧
                 →  hevc::Channel             海思 / FFmpeg CPU / D3D11VA
                 →  hevc::Picture
                 →  ImageOutput              转换、复用 Surface、窗口绘制
```

本地文件按内容建索引，从 `hevc::Stream` 经文件调度器进入同一套 `Channel` 和 `ImageOutput`。本地定位使用独立画面组，连续网络流使用单通道。历史命名空间 `hevc` 同时服务 H.264、H.265 和 AV1。

## 模块边界

| 模块 | 代码 | 职责 |
| --- | --- | --- |
| video_capture | `transport.h`、`network.cpp` | Winsock、TCP 监听、抢占半开连接、按需精确读取、UDP 数据报、临时故障重绑 |
| hvs_protocol | `parser.h`、`hvs_parser.cpp`、`protocol.cpp` | 识别版本、校验、分片重组、序号、来源与会话切换 |
| video_network | `receiver.cpp`、`frame_buffer.cpp` | 线程交接、队列上限、节奏控制、过载追帧和状态发布 |
| video_recovery | `live_decoder.cpp` | 发现帧号空洞、验证独立关键帧、重建解码通道、忽略旧会话 |
| hevc | `stream.cpp`、`av1_units.h`、`decoder.cpp`、`channel.h` | 识别码流、建立索引、创建通道、文件解码调度 |
| 编解码后端 | `hisi_decoder.cpp`、`ffmpeg_decoder.cpp`、`gpu.cpp` | 海思 SDK、FFmpeg 解码与解析、硬解能力检测和读回 |
| video_display | `display.cpp`、`display.h` | 共享的 YUV 转 BGRA、可复用像素缓冲、GDI 输出 |
| playback / player | `playback.cpp`、`player.cpp`、`view.cpp` | 任务切换、状态、帧交接和用户界面 |
| video_sender | `sender.cpp`、`stream_send.cpp` | 命令行测试发送端，独立于播放器的接收库 |

## 网络保存和文件回放

- `network.cpp` 的套接字读操作先将原始字节交给 `CaptureObserver::received`，再交给协议解析器。解析器输出的帧由 `Receiver::enqueue` 在进入实时环形队列前交给 `CaptureObserver::parsed`。两处都只在保存启用时复制数据。写盘代码在 `recording.cpp`，与解码线程和 UI 分离。
- `Playback::listen` 与 `Playback::replay` 走同一条 `Receiver → ProtocolFactory → FrameEvents → LiveDecoder → ImageOutput` 路径。`raw_file.cpp` 仅还原传输事件，TCP 提供同一套 `ReadBytes` 接口，UDP 重放来源、报文和计时。文件结束时解析器可用 `endOfInput()` 排空未完成的重排窗口。替换协议时，两种入口传同一个工厂即可。`tests/pipeline_test.cpp` 用自定义的三字节包头验证这一点。
- VRAW v1 的 8 字节文件头依次是 ASCII `VRAW`、版本 1、UDP 标志（TCP 为 0，UDP 为 1）和两个保留字节。每条记录头 24 字节，依次为相对微秒数（8）、负载字节数（4）、IPv4（4）、端口（2）、事件（1）、保留（5），其后为原始字节。来源地址和端口保持网络字节序，其余数字为小端。事件 1 表示可以开始解析的 TCP 块，2 为续块，3 为 TCP 连接结束，4 为完整 UDP 报文，5 为重新绑定。无 HVS 专用字段。

## 换协议时改哪里

[协议层维护与附属推流代码](协议层与附属推流代码.md)提供文件改动对照表、HVS2 字节示例、工厂接入和双端联调步骤。

1. 实现 `net::ProtocolParser`。构造时接收 `net::FrameEvents &`，所有状态归当前监听器所有。协议模块可以依赖标准库和 `parser.h`，无需包含 Winsock、FFmpeg、海思或窗口头文件。
2. TCP 的 `stream(read)` 每条连接调用一次。由传输层通知会话开始和结束。帧间空闲允许返回 `Read::Idle`，读取部分记录发生断流时返回 `Read::Closed`。仅在完整结束记录后返回 true。先校验长度，再将数据直接读入帧的最终缓冲。
3. UDP 的 `datagram` 收到借用的字节和来源端点，返回后这段内存立即失效。解析器负责会话识别、重排、去重、超时和通知 `begin/finish`。`tick` 在没有新包时也会执行。源地址和端口保持网络字节序。
4. 向 `enqueue` 移交一帧 `video::EncodedFrame`。`number` 是解码顺序的连续帧号，保留真正丢失的空洞。`data` 仅包含 AU 或 TU。`independent` 表示不依赖前文即可恢复。`periodUs` 为帧间隔，0 表示不指定。接收器填入 `connection` 和 `arrived`。空帧由接收器在会话结束、队列排空后产生。采集端不要自行提交空载荷。
5. 在调用 `Playback::listen(endpoint, backend, factory)` 时传入工厂，或用新的协议模块提供 `net::defaultProtocol`。工程的默认实现位于 `hvs_parser.cpp`。若有多种协议供用户选择，在界面入口把选择映射到对应工厂。发送端需要使用匹配的封装。

`tests/pipeline_test.cpp` 演示了另一种可运行的解析器。测试只发送两字节长度、一字节帧号和压缩图像，验证 TCP、UDP、缺帧、半途重连、自动寻找 AV1 关键帧和可替换的显示输出。厂家私有协议和 RTP 暂未提供现成适配器。RTP 等协议的分片和包序号须先映射到帧级数据与帧号。

## 性能和恢复约束

- 套接字与解码分线程工作。传输层不创建图像对象，压缩帧使用移动语义进入环形缓存。TCP 按长度直接读取载荷，UDP 按片写入重组缓冲。
- 缓存限制为 60 帧或 32 MiB。溢出时优先保留可解码的最新一组，无法恢复时等待新关键帧。换会话清除旧队列，解码线程丢弃先前的参考图像，UI 可继续显示上一张完整画面。
- `Channel::push/drain` 统一处理延迟输出与显示顺序。`Picture` 的平面只在回调内有效。文件播放保留最多三张待显示画面，实时播放优先保留最新预览。预览转色负载过高时可跳过预览，保留参考帧解码。
- `ImageOutput::convert` 在解码线程执行，`present` 在 UI 线程执行。替换实现需保证生命周期覆盖 `Playback`，且两个调用可同时发生。默认实现沿用 SSE2 转色、D3D11VA 异步读回队列和 Win32 绘制路径。
- 新视频编码的支持涉及码流识别、恢复条件、解码后端和能力查询。若仅替换传输封装，且输出仍满足上述帧约定，后端和显示可以复用。
