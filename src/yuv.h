// 色彩转换：抓屏得到的 BGRX 和视频用的 YUV 之间互转。纯计算，不依赖界面，也不依赖 ffmpeg。
//   录制：BGRX → NV12（H.264 编码器的输入）
//   播放：NV12 → BGRX（硬件解码读回内存的画面）、I420 → BGRX（软件解码交出来的画面）
// 两个方向都是整数运算、limited range（Y 在 16–235，U、V 在 16–240）。SSE2 的实现和测试里朴素的 C 实现逐字节一致。
#pragma once

namespace yuv {

// 色彩矩阵。转换时用的矩阵要和写进文件的标记一致，解码的时候按标记选（设计文档第 3.3、5 节）
enum class Matrix { Bt601, Bt709 };

// 按画面的尺寸选矩阵：宽不小于 1280 或高不小于 720 用 BT.709，否则 BT.601。纯函数
Matrix matrixForSize(int width, int height);

// 下面三个函数的 Stride 都是「每行多少个字节」，可以比 width × 每像素字节数大（行尾的填充不参与计算，
// 输出缓冲里的填充也不会被写）。
// width、height 都必须是偶数（H.264 的 4:2:0 采样要求每边是 2 的倍数）、大于 0 且不超过 0x7fff
//（和 videnc、gifenc 一致的尺寸上限；压在这个数下面，int 运算里宽 ×4 也决不会溢出），
// 否则返回 false、什么都不写。

// BGRX（每像素 4 个字节：B、G、R、第 4 个字节不用）转成 NV12：亮度平面 Y，加上交错的色度平面 UV（u v u v …）。
// 色度是每 2×2 个像素取平均。
bool bgrxToNv12(const unsigned char* bgrx, int bgrxStride, int width, int height, unsigned char* yPlane,
                int yStride, unsigned char* uvPlane, int uvStride, Matrix matrix);

// NV12 转回 BGRX。每像素的第 4 个字节写 255。
bool nv12ToBgrx(const unsigned char* yPlane, int yStride, const unsigned char* uvPlane, int uvStride,
                int width, int height, unsigned char* bgrx, int bgrxStride, Matrix matrix);

// I420（Y、U、V 是三个各自分开的平面）转回 BGRX。每像素的第 4 个字节写 255。
bool i420ToBgrx(const unsigned char* yPlane, int yStride, const unsigned char* uPlane, int uStride,
                const unsigned char* vPlane, int vStride, int width, int height, unsigned char* bgrx,
                int bgrxStride, Matrix matrix);

}  // namespace yuv
