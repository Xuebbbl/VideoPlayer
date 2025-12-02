// player_sdl_ffmpeg.h
#pragma once

// 播放一个视频文件（阻塞）
// 注意：内部会循环解码 + 渲染，直到播放完或被 request_stop_playback() 打断
void play_video_with_sdl_ffmpeg(const char *filename);

// 请求停止当前播放（线程安全）
void request_stop_playback();

// 设置 SDL 要嵌入的原生窗口句柄（来自 Qt 的 winId()）
// 这里不用 WId，而是用 void*，避免在此处依赖 Qt 头文件
void set_sdl_native_window_handle(void* native_handle);
