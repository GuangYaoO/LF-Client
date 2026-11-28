#ifndef GAME_CLIENT_WIC_IMAGE_H
#define GAME_CLIENT_WIC_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>

/**
 * 用 Windows WIC 把内存里的图片（JPEG/PNG/BMP…，只要系统装了对应解码器）
 * 解码成 32bpp RGBA，并把四角按圆角裁掉（带抗锯齿）。
 * 成功返回 true，vOut 大小 Width*Height*4。
 */
bool WicImageToRgba(const unsigned char *pData, size_t Size, std::vector<uint8_t> &vOut, int &Width, int &Height);

#endif
