// player_sdl_ffmpeg.cpp
#include "player_sdl_ffmpeg.h"

#include <iostream>
#include <thread>
#include <chrono>
#include <string>
#include <atomic>
#include <vector>

extern "C"{
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>

#include <SDL2/SDL.h>
}

// 全局停止标记（非常简单粗暴，但足够应付 demo）
static std::atomic_bool g_stop_requested{false};

// 全局存储 Qt 传来的原生窗口句柄（SDL_CreateWindowFrom 用）
static void* g_sdl_native_window = nullptr;

void request_stop_playback()
{
    g_stop_requested.store(true);
}

void set_sdl_native_window_handle(void* native_handle)
{
    g_sdl_native_window = native_handle;
}

// RAII 管理 FFmpeg 资源
struct FFmpegContext {
    AVFormatContext *fmtCtx = nullptr;//格式上下文，负责整个媒体文件的封装层。
    AVCodecContext  *codecCtx = nullptr;//解码器上下文。
    const AVCodec   *codec = nullptr;//解码器类型。
    AVFrame         *frame = nullptr;//解码出来的原始帧（通常是 YUV）。
    AVFrame         *frameRGBA = nullptr;//转换成 RGBA 后的帧（给 SDL 用）。
    SwsContext      *swsCtx = nullptr;//做像素格式转换的上下文。
    uint8_t         *buffer = nullptr;//frameRGBA 的实际像素内存。
    int videoStreamIndex = -1;//选定的视频流索引。

    // ===== 音频相关（新加）=====
    int audioStreamIndex = -1;
    AVCodecContext *audioCodecCtx = nullptr;
    const AVCodec  *audioCodec = nullptr;
    AVFrame        *audioFrame = nullptr;
    SwrContext     *swrCtx = nullptr;

    ~FFmpegContext() {
        if (buffer)        { av_free(buffer); buffer = nullptr; }
        if (frameRGBA)     { av_frame_free(&frameRGBA); }
        if (frame)         { av_frame_free(&frame); }
        if (codecCtx)      { avcodec_free_context(&codecCtx); }

        if (audioFrame)    { av_frame_free(&audioFrame); }
        if (audioCodecCtx) { avcodec_free_context(&audioCodecCtx); }
        if (swrCtx)        { swr_free(&swrCtx); }

        if (fmtCtx)        { avformat_close_input(&fmtCtx); }
        if (swsCtx)        { sws_freeContext(swsCtx); }
    }
};

void play_video_with_sdl_ffmpeg(const char *filename)
{
    g_stop_requested.store(false);  // 新一轮播放前清零

    // ===== 1. 初始化 FFmpeg =====
    av_log_set_level(AV_LOG_ERROR);
    avformat_network_init();

    FFmpegContext ctx;
    // ✅ 在这里加上音频相关的几个状态变量
    SDL_AudioSpec    wantSpec{};   // 想要的音频参数（采样率、格式、声道数等）
    SDL_AudioSpec    haveSpec{};   // 实际打开设备返回的参数
    SDL_AudioDeviceID audioDev = 0; // SDL 打开的音频设备句柄
    std::vector<uint8_t> audioBuffer; // 暂存重采样后的 PCM 数据

    if (avformat_open_input(&ctx.fmtCtx, filename, nullptr, nullptr) < 0) {
        std::cerr << "无法打开文件: " << filename << std::endl;
        return;
    }

    if (avformat_find_stream_info(ctx.fmtCtx, nullptr) < 0) {
        std::cerr << "无法读取流信息\n";
        return;
    }

    // 找视频流
    for (unsigned int i = 0; i < ctx.fmtCtx->nb_streams; ++i) {
        if (ctx.fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && ctx.videoStreamIndex < 0) {
            ctx.videoStreamIndex = static_cast<int>(i);
        }else if (ctx.fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && ctx.audioStreamIndex < 0) {
            ctx.audioStreamIndex = static_cast<int>(i);
        }
    }
    if (ctx.videoStreamIndex == -1) {
        std::cerr << "没有找到视频流\n";
        return;
    }

    AVStream *videoStream = ctx.fmtCtx->streams[ctx.videoStreamIndex];
    //针对每个流维护一个对应的 AVCodecParameters
    AVCodecParameters *codecpar = videoStream->codecpar;
    //通过codec id和 avcodec_find_decoder 函数可以找到对应已经注册的解码器，
    //返回 AVCodec 指针，该组件能让我们知道如何编解码这个流。
    ctx.codec = avcodec_find_decoder(codecpar->codec_id);
    if (!ctx.codec) {
        std::cerr << "找不到对应解码器\n";
        return;
    }
    //创建解码器上下文对象
    ctx.codecCtx = avcodec_alloc_context3(ctx.codec);
    if (!ctx.codecCtx) {
        std::cerr << "分配解码上下文失败\n";
        return;
    }
    //用“流参数”填充这个上下文
    if (avcodec_parameters_to_context(ctx.codecCtx, codecpar) < 0) {
        std::cerr << "codecpar -> codecCtx 失败\n";
        return;
    }
    //真正“打开”解码器
    if (avcodec_open2(ctx.codecCtx, ctx.codec, nullptr) < 0) {
        std::cerr << "打开解码器失败\n";
        return;
    }

    int videoW = ctx.codecCtx->width;
    int videoH = ctx.codecCtx->height;
    if (videoW <= 0 || videoH <= 0) {
        std::cerr << "视频宽高异常\n";
        return;
    }
    // ========= 在视频之后，尝试打开【音频】解码器 =========
    if (ctx.audioStreamIndex >= 0) {
        AVStream *audioStream = ctx.fmtCtx->streams[ctx.audioStreamIndex];
        AVCodecParameters *apar = audioStream->codecpar;

        ctx.audioCodec = avcodec_find_decoder(apar->codec_id);
        if (!ctx.audioCodec) {
            std::cerr << "找不到音频解码器\n";
        } else {
            ctx.audioCodecCtx = avcodec_alloc_context3(ctx.audioCodec);
            if (!ctx.audioCodecCtx) {
                std::cerr << "分配音频解码上下文失败\n";
            } else if (avcodec_parameters_to_context(ctx.audioCodecCtx, apar) < 0) {
                std::cerr << "音频 codecpar -> codecCtx 失败\n";
            } else if (avcodec_open2(ctx.audioCodecCtx, ctx.audioCodec, nullptr) < 0) {
                std::cerr << "打开音频解码器失败\n";
            } else {
                // 分配一个音频帧，用来接收解码后的 PCM
                ctx.audioFrame = av_frame_alloc();
                if (!ctx.audioFrame) {
                    std::cerr << "分配音频帧失败\n";
                }
            }
        }
    }
    // 如果 ctx.audioStreamIndex < 0，就什么都不做（没有音频，只能静音播放视频）
    // 分配帧
    // ctx.frame     = av_frame_alloc();  // 解码器输出：原始 YUV 帧（解码上下文管理）
    // ctx.frameRGBA = av_frame_alloc();  // 你自己准备的：显示用 RGBA 帧（自己 malloc 的 buffer）

    ctx.frame = av_frame_alloc();//“解码器吐出的原始 YUV 帧描述 + 指针”
    ctx.frameRGBA = av_frame_alloc();
    // typedef struct AVFrame {
    //     uint8_t *data[8];     // 每个平面的起始地址
    //     int      linesize[8]; // 每个平面一行多少字节
    //     int      width, height;
    //     int      format;      // 像素格式
    //     int64_t  pts;         // 时间戳
    //     // ... 其他一堆字段（引用计数、通道布局、元数据等）
    // } AVFrame;

    if (!ctx.frame || !ctx.frameRGBA) {
        std::cerr << "分配 AVFrame 失败\n";
        return;
    }

    // 分配 RGBA 缓存
    int numBytes = av_image_get_buffer_size(AV_PIX_FMT_RGBA, videoW, videoH, 1);
    ctx.buffer = (uint8_t*)av_malloc(numBytes);//分配一整块足够大的连续内存。
    if (!ctx.buffer) {
        std::cerr << "分配 RGBA buffer 失败\n";
        return;
    }

    if (av_image_fill_arrays(ctx.frameRGBA->data, ctx.frameRGBA->linesize,//输出：每个平面的 data 指针，输出：每个平面的行跨度（每行多少字节）
                             ctx.buffer, AV_PIX_FMT_RGBA,//输入：你刚刚 malloc 的那块连续内存，输入：像素格式，告诉它怎么切这块内存
                             videoW, videoH, 1) < 0) {//输入：对齐要求（align）
        std::cerr << "填充 RGBA 数组失败\n";
        return;
    }

    // “创建一个颜色空间 / 像素格式 / 尺寸变换器，从 解码出来的格式 → RGBA，分辨率保持不变，用双线性插值。”
    ctx.swsCtx = sws_getContext(//根据 源宽高 + 源像素格式，以及 目标宽高 + 目标像素格式 + 插值方式，
                                //创建一个 SwsContext，后面每一帧就用 sws_scale() 在这个上下文里做转换。
        videoW, videoH, ctx.codecCtx->pix_fmt,// 输入特征
        videoW, videoH, AV_PIX_FMT_RGBA,// 输出特征
        SWS_BILINEAR, nullptr, nullptr, nullptr
        );
    // 这是一个 flags，控制缩放算法（scale）和一定程度上的质量 / 性能：
    //常见值有：
    //SWS_FAST_BILINEAR：更快，质量一般；
    //SWS_BILINEAR：标准双线性插值，质量和速度折中；
    //SWS_BICUBIC：立方插值，质量更好，稍慢；
    //SWS_LANCZOS：高质量插值，用于精细缩放。

    if (!ctx.swsCtx) {
        std::cerr << "创建 swsContext 失败\n";
        return;
    }

    // ===== 2. 初始化 SDL2 视频 =====
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {//初始化视频子系统 +初始化定时器子系统
        std::cerr << "SDL_Init 失败: " << SDL_GetError() << std::endl;
        return;
    }

    std::string title = std::string("SDL2 Video Player - ") + filename;

    SDL_Window *window = nullptr;

    if (g_sdl_native_window) {
        // 有 Qt 传来的原生窗口 → 嵌入这个窗口，而不是新建顶层窗
        window = SDL_CreateWindowFrom(g_sdl_native_window);
        if (!window) {
            std::cerr << "SDL_CreateWindowFrom 失败: " << SDL_GetError() << std::endl;
            SDL_Quit();
            return;
        }
        SDL_SetWindowTitle(window, title.c_str());
    } else {
        // 没有宿主窗口 → 退回到独立 SDL 窗口
        window = SDL_CreateWindow(
            title.c_str(),
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            videoW, videoH,
            SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE
            );
        if (!window) {
            std::cerr << "SDL_CreateWindow 失败: " << SDL_GetError() << std::endl;
            SDL_Quit();
            return;
        }
    }

    SDL_Renderer *renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC
        );
    if (!renderer) {
        std::cerr << "SDL_CreateRenderer 失败: " << SDL_GetError() << std::endl;
        SDL_DestroyWindow(window);
        SDL_Quit();
        return;
    }

    SDL_Texture *texture = SDL_CreateTexture(//Texture（纹理）就是一张存在 GPU 里的图片 / 像素数据，把这张图片“上传到显卡”后的那份拷贝
        renderer,
        SDL_PIXELFORMAT_RGBA32,
        SDL_TEXTUREACCESS_STREAMING,//说明这张纹理会经常被“更新内容”（很适合视频帧这种）
        videoW, videoH
        );
    if (!texture) {
        std::cerr << "SDL_CreateTexture 失败: " << SDL_GetError() << std::endl;
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return;
    }
    if (ctx.audioCodecCtx && ctx.audioFrame) {
        // 1) 输入 / 输出采样格式、采样率
        enum AVSampleFormat in_sample_fmt  = ctx.audioCodecCtx->sample_fmt;
        enum AVSampleFormat out_sample_fmt = AV_SAMPLE_FMT_S16;  // 给 SDL 用的
        int in_sample_rate  = ctx.audioCodecCtx->sample_rate;
        int out_sample_rate = in_sample_rate;

        // 2) 输入 / 输出声道布局（FFmpeg 7 用 AVChannelLayout）
        AVChannelLayout in_ch_layout  = ctx.audioCodecCtx->ch_layout;
        AVChannelLayout out_ch_layout{};

        // 如果解码器没有把声道布局填好，就给一个默认布局（这里偷懒用 2 声道）
        if (!av_channel_layout_check(&in_ch_layout) || in_ch_layout.nb_channels == 0) {
            av_channel_layout_default(&in_ch_layout, 2);
        }
        av_channel_layout_copy(&out_ch_layout, &in_ch_layout);

        // 3) 创建 SwrContext（重采样 + 格式转换）
        ctx.swrCtx = nullptr;
        int swr_ret = swr_alloc_set_opts2(
            &ctx.swrCtx,
            &out_ch_layout,  out_sample_fmt,  out_sample_rate,
            &in_ch_layout,   in_sample_fmt,   in_sample_rate,
            0, nullptr
            );
        if (swr_ret < 0 || !ctx.swrCtx || swr_init(ctx.swrCtx) < 0) {
            std::cerr << "初始化 swrCtx 失败，关闭音频\n";
            swr_free(&ctx.swrCtx);
        } else {
            // 4) 打开 SDL 音频设备
            SDL_zero(wantSpec);
            wantSpec.freq     = out_sample_rate;
            wantSpec.format   = AUDIO_S16SYS;
            wantSpec.channels = (Uint8)out_ch_layout.nb_channels;  // ✅ 用 ch_layout.nb_channels
            wantSpec.silence  = 0;
            wantSpec.samples  = 1024;
            wantSpec.callback = nullptr; // 我们用 SDL_QueueAudio

            audioDev = SDL_OpenAudioDevice(nullptr, 0, &wantSpec, &haveSpec, 0);
            if (!audioDev) {
                std::cerr << "SDL_OpenAudioDevice 失败: " << SDL_GetError() << std::endl;
                swr_free(&ctx.swrCtx);
            } else {
                SDL_PauseAudioDevice(audioDev, 0); // 开始播放
            }
        }
    }


    // ===== 3. 解码 & 渲染循环 =====
    AVPacket *packet = av_packet_alloc();
    if (!packet) {
        std::cerr << "分配 AVPacket 失败\n";
        SDL_DestroyTexture(texture);
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return;
    }

    bool quit = false;

    // 👉 音频输出缓存（全局或静态也行，这里为了简单写在外面）
    while (!quit && !g_stop_requested.load()) {
        // 处理 SDL 事件
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) {
                quit = true;
            }
        }
        if (g_stop_requested.load()) {
            break;
        }

        // 读取一帧“压缩数据包”
        if (av_read_frame(ctx.fmtCtx, packet) < 0) {
            // 读不到数据表示播放结束
            break;
        }

        // =========================
        // ① 视频流：解码 + sws 转 RGBA + SDL 渲染
        // =========================
        if (packet->stream_index == ctx.videoStreamIndex) {
            if (avcodec_send_packet(ctx.codecCtx, packet) == 0) {
                while (!g_stop_requested.load()) {
                    int ret = avcodec_receive_frame(ctx.codecCtx, ctx.frame);
                    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                        break;
                    } else if (ret < 0) {
                        std::cerr << "视频解码出错\n";
                        quit = true;
                        break;
                    }

                    // 像素转换 -> RGBA
                    sws_scale(ctx.swsCtx,
                              ctx.frame->data, ctx.frame->linesize,
                              0, videoH,
                              ctx.frameRGBA->data, ctx.frameRGBA->linesize);

                    // 更新纹理
                    SDL_UpdateTexture(
                        texture, nullptr,
                        ctx.frameRGBA->data[0],
                        ctx.frameRGBA->linesize[0]
                        );

                    // 渲染
                    SDL_RenderClear(renderer);
                    SDL_RenderCopy(renderer, texture, nullptr, nullptr);
                    SDL_RenderPresent(renderer);

                    // 简单控制帧率（约 25fps）
                    std::this_thread::sleep_for(std::chrono::milliseconds(40));
                }
            }
        }
        // =========================
        // ② 音频流：解码 + 重采样 + SDL_QueueAudio
        // =========================
        else if (packet->stream_index == ctx.audioStreamIndex &&
                 ctx.audioCodecCtx && ctx.audioFrame &&
                 ctx.swrCtx && audioDev != 0)
        {
            if (avcodec_send_packet(ctx.audioCodecCtx, packet) == 0) {
                while (!g_stop_requested.load()) {
                    int ret = avcodec_receive_frame(ctx.audioCodecCtx, ctx.audioFrame);
                    if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
                        break;
                    } else if (ret < 0) {
                        std::cerr << "音频解码出错\n";
                        break;
                    }

                    // ====== 用 swr 把音频重采样成 S16，方便喂 SDL ======

                    // swr 内部还积压多少输入样本
                    int64_t delay = swr_get_delay(ctx.swrCtx,
                                                  ctx.audioCodecCtx->sample_rate);

                    int out_samples = av_rescale_rnd(
                        delay + ctx.audioFrame->nb_samples,
                        haveSpec.freq,                     // 输出采样率
                        ctx.audioCodecCtx->sample_rate,    // 输入采样率
                        AV_ROUND_UP
                        );

                    int out_channels = haveSpec.channels;
                    int out_bytes = av_samples_get_buffer_size(
                        nullptr,
                        out_channels,
                        out_samples,
                        AV_SAMPLE_FMT_S16,
                        1
                        );
                    if (out_bytes <= 0) {
                        continue;
                    }

                    audioBuffer.resize(out_bytes);
                    uint8_t *out_data[1] = { audioBuffer.data() };

                    int converted = swr_convert(
                        ctx.swrCtx,
                        out_data, out_samples,                     // 输出
                        (const uint8_t**)ctx.audioFrame->data,     // 输入
                        ctx.audioFrame->nb_samples
                        );
                    if (converted < 0) {
                        std::cerr << "swr_convert 失败\n";
                        continue;
                    }

                    int valid_bytes = av_samples_get_buffer_size(
                        nullptr,
                        out_channels,
                        converted,
                        AV_SAMPLE_FMT_S16,
                        1
                        );
                    if (valid_bytes > 0) {
                        SDL_QueueAudio(audioDev, audioBuffer.data(), valid_bytes);
                        SDL_PauseAudioDevice(audioDev, 0);  // 确保设备开始播放
                    }
                }
            }
        }

        // 用完 packet 要解引用，否下一次 av_read_frame 会出问题
        av_packet_unref(packet);
    }

    av_packet_free(&packet);

    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    std::cout << "播放结束\n";
}

