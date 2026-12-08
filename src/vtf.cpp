#include "vtf.h"

#include <algorithm>
#include <cstring>

namespace {

enum Format {
    RGBA8888 = 0, ABGR8888 = 1, RGB888 = 2, BGR888 = 3, RGB565 = 4, ARGB8888 = 11, BGRA8888 = 12,
    DXT1 = 13, DXT3 = 14, DXT5 = 15, BGRX8888 = 16, BGR565 = 17, DXT1_ONEBITALPHA = 20,
};

// Bytes for one mip of the given size; 0 for formats we don't decode.
size_t MipBytes(int fmt, int w, int h) {
    int bw = std::max(1, (w + 3) / 4), bh = std::max(1, (h + 3) / 4);
    switch (fmt) {
        case DXT1: case DXT1_ONEBITALPHA: return (size_t)bw * bh * 8;
        case DXT3: case DXT5: return (size_t)bw * bh * 16;
        case RGBA8888: case ABGR8888: case ARGB8888: case BGRA8888: case BGRX8888: return (size_t)w * h * 4;
        case RGB888: case BGR888: return (size_t)w * h * 3;
        case RGB565: case BGR565: return (size_t)w * h * 2;
        default: return 0;
    }
}

void Rgb565(uint16_t c, uint8_t out[3]) {
    out[0] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
    out[1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
    out[2] = (uint8_t)((c & 31) * 255 / 31);
}

// Colour part of a DXT block (8 bytes) into a 4x4 RGBA block.
void DecodeColorBlock(const uint8_t* b, uint8_t px[16][4], bool dxt1) {
    uint16_t c0 = (uint16_t)(b[0] | b[1] << 8), c1 = (uint16_t)(b[2] | b[3] << 8);
    uint8_t pal[4][4];
    Rgb565(c0, pal[0]);
    Rgb565(c1, pal[1]);
    pal[0][3] = pal[1][3] = 255;
    if (!dxt1 || c0 > c1) {
        for (int i = 0; i < 3; ++i) {
            pal[2][i] = (uint8_t)((2 * pal[0][i] + pal[1][i]) / 3);
            pal[3][i] = (uint8_t)((pal[0][i] + 2 * pal[1][i]) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int i = 0; i < 3; ++i) {
            pal[2][i] = (uint8_t)((pal[0][i] + pal[1][i]) / 2);
            pal[3][i] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    uint32_t bits = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
    for (int i = 0; i < 16; ++i) memcpy(px[i], pal[(bits >> (2 * i)) & 3], 4);
}

void DecodeDxt(const uint8_t* src, int fmt, int w, int h, std::vector<uint8_t>& out) {
    int bw = std::max(1, (w + 3) / 4), bh = std::max(1, (h + 3) / 4);
    size_t blockSize = (fmt == DXT1 || fmt == DXT1_ONEBITALPHA) ? 8 : 16;
    for (int by = 0; by < bh; ++by) {
        for (int bx = 0; bx < bw; ++bx) {
            const uint8_t* b = src + ((size_t)by * bw + bx) * blockSize;
            uint8_t px[16][4];
            if (blockSize == 8) {
                DecodeColorBlock(b, px, true);
            } else {
                DecodeColorBlock(b + 8, px, false);
                if (fmt == DXT3) {
                    for (int i = 0; i < 16; ++i) {
                        int nib = (b[i / 2] >> ((i & 1) * 4)) & 15;
                        px[i][3] = (uint8_t)(nib * 17);
                    }
                } else {   // DXT5 interpolated alpha
                    uint8_t a[8];
                    a[0] = b[0];
                    a[1] = b[1];
                    if (a[0] > a[1]) {
                        for (int i = 1; i < 7; ++i) a[i + 1] = (uint8_t)(((7 - i) * a[0] + i * a[1]) / 7);
                    } else {
                        for (int i = 1; i < 5; ++i) a[i + 1] = (uint8_t)(((5 - i) * a[0] + i * a[1]) / 5);
                        a[6] = 0;
                        a[7] = 255;
                    }
                    uint64_t bits = 0;
                    for (int i = 0; i < 6; ++i) bits |= (uint64_t)b[2 + i] << (8 * i);
                    for (int i = 0; i < 16; ++i) px[i][3] = a[(bits >> (3 * i)) & 7];
                }
            }
            for (int i = 0; i < 16; ++i) {
                int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x < w && y < h) memcpy(&out[((size_t)y * w + x) * 4], px[i], 4);
            }
        }
    }
}

void DecodeLinear(const uint8_t* src, int fmt, int w, int h, std::vector<uint8_t>& out) {
    size_t n = (size_t)w * h;
    for (size_t i = 0; i < n; ++i) {
        uint8_t* d = &out[i * 4];
        switch (fmt) {
            case RGBA8888: memcpy(d, src + i * 4, 4); break;
            case ABGR8888: d[0] = src[i * 4 + 3]; d[1] = src[i * 4 + 2]; d[2] = src[i * 4 + 1]; d[3] = src[i * 4]; break;
            case ARGB8888: d[0] = src[i * 4 + 1]; d[1] = src[i * 4 + 2]; d[2] = src[i * 4 + 3]; d[3] = src[i * 4]; break;
            case BGRA8888: d[0] = src[i * 4 + 2]; d[1] = src[i * 4 + 1]; d[2] = src[i * 4]; d[3] = src[i * 4 + 3]; break;
            case BGRX8888: d[0] = src[i * 4 + 2]; d[1] = src[i * 4 + 1]; d[2] = src[i * 4]; d[3] = 255; break;
            case RGB888: d[0] = src[i * 3]; d[1] = src[i * 3 + 1]; d[2] = src[i * 3 + 2]; d[3] = 255; break;
            case BGR888: d[0] = src[i * 3 + 2]; d[1] = src[i * 3 + 1]; d[2] = src[i * 3]; d[3] = 255; break;
            case RGB565:
            case BGR565: {
                uint8_t c[3];
                Rgb565((uint16_t)(src[i * 2] | src[i * 2 + 1] << 8), c);
                if (fmt == BGR565) std::swap(c[0], c[2]);
                d[0] = c[0]; d[1] = c[1]; d[2] = c[2]; d[3] = 255;
                break;
            }
        }
    }
}

template <typename T>
T Get(const std::string& s, size_t off) {
    T v{};
    if (off + sizeof(T) <= s.size()) memcpy(&v, s.data() + off, sizeof(T));
    return v;
}

} // namespace

bool DecodeVtf(const std::string& d, std::vector<uint8_t>& rgba, int& width, int& height) {
    if (d.size() < 64 || memcmp(d.data(), "VTF\0", 4) != 0) return false;
    uint32_t major = Get<uint32_t>(d, 4), minor = Get<uint32_t>(d, 8), headerSize = Get<uint32_t>(d, 12);
    if (major != 7) return false;
    int w = Get<uint16_t>(d, 16), h = Get<uint16_t>(d, 18);
    uint32_t flags = Get<uint32_t>(d, 20);
    int frames = std::max<int>(1, Get<uint16_t>(d, 24));
    int fmt = Get<int32_t>(d, 52);
    int mips = std::max<int>(1, (uint8_t)d[56]);
    int lowFmt = Get<int32_t>(d, 57);
    int lowW = (uint8_t)d[61], lowH = (uint8_t)d[62];
    int depth = minor >= 2 ? std::max<int>(1, Get<uint16_t>(d, 63)) : 1;
    int faces = (flags & 0x4000) ? (minor < 5 ? 7 : 6) : 1;   // environment maps
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || MipBytes(fmt, w, h) == 0) return false;

    size_t dataOffset = 0;
    if (minor >= 3) {
        uint32_t count = Get<uint32_t>(d, 68);
        for (uint32_t i = 0; i < count && i < 32; ++i) {
            size_t e = 80 + (size_t)i * 8;
            if ((uint8_t)d[e] == 0x30 && d[e + 1] == 0 && d[e + 2] == 0) dataOffset = Get<uint32_t>(d, e + 4);
        }
        if (!dataOffset) return false;
    } else {
        size_t lowBytes = lowFmt < 0 ? 0 : MipBytes(lowFmt, lowW, lowH);
        dataOffset = headerSize + lowBytes;
    }

    // Mips are stored smallest first; the full-size one comes last.
    for (int m = mips - 1; m >= 1; --m)
        dataOffset += MipBytes(fmt, std::max(1, w >> m), std::max(1, h >> m)) * frames * faces * depth;
    size_t size = MipBytes(fmt, w, h);
    if (dataOffset + size > d.size()) return false;

    rgba.assign((size_t)w * h * 4, 0);
    const uint8_t* src = (const uint8_t*)d.data() + dataOffset;
    if (fmt == DXT1 || fmt == DXT1_ONEBITALPHA || fmt == DXT3 || fmt == DXT5) DecodeDxt(src, fmt, w, h, rgba);
    else DecodeLinear(src, fmt, w, h, rgba);
    width = w;
    height = h;
    return true;
}
