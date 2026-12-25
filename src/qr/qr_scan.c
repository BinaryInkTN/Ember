#include "qr_scan.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#include "stb_image.h"

#include "quirc.h"

static uint8_t *downscale_gray(const uint8_t *src, int sw, int sh, int dw,
                               int dh)
{
    uint8_t *dst = malloc((size_t)dw * (size_t)dh);
    if (!dst)
        return NULL;
    for (int dy = 0; dy < dh; ++dy) {
        int sy0 = (int)((int64_t)dy * sh / dh);
        int sy1 = (int)((int64_t)(dy + 1) * sh / dh);
        if (sy1 <= sy0)
            sy1 = sy0 + 1;
        if (sy1 > sh)
            sy1 = sh;
        for (int dx = 0; dx < dw; ++dx) {
            int sx0 = (int)((int64_t)dx * sw / dw);
            int sx1 = (int)((int64_t)(dx + 1) * sw / dw);
            if (sx1 <= sx0)
                sx1 = sx0 + 1;
            if (sx1 > sw)
                sx1 = sw;
            unsigned sum = 0;
            unsigned count = 0;
            for (int y = sy0; y < sy1; ++y) {
                const uint8_t *row = src + (size_t)y * (size_t)sw;
                for (int x = sx0; x < sx1; ++x) {
                    sum += row[x];
                    ++count;
                }
            }
            dst[(size_t)dy * (size_t)dw + (size_t)dx] =
                count ? (uint8_t)(sum / count) : 0;
        }
    }
    return dst;
}

bool qr_scan_image_file(const char *path, char *out, size_t out_size)
{
    if (!path || !path[0] || !out || out_size == 0)
        return false;
    out[0] = '\0';
    int width = 0, height = 0, channels = 0;
    if (!stbi_info(path, &width, &height, &channels) || width <= 0 ||
        height <= 0 || (int64_t)width * height > 50000000)
        return false;
    uint8_t *pixels = stbi_load(path, &width, &height, &channels, 1);
    if (!pixels || width <= 0 || height <= 0) {
        if (pixels)
            stbi_image_free(pixels);
        return false;
    }

    uint8_t *scaled = NULL;
    int max_side = 2048;
    if (width > max_side || height > max_side) {
        int dw = width;
        int dh = height;
        if (dw > max_side) {
            dh = dh * max_side / dw;
            dw = max_side;
        }
        if (dh > max_side) {
            dw = dw * max_side / dh;
            dh = max_side;
        }
        if (dw < 1)
            dw = 1;
        if (dh < 1)
            dh = 1;
        scaled = downscale_gray(pixels, width, height, dw, dh);
        if (scaled) {
            stbi_image_free(pixels);
            pixels = scaled;
            width = dw;
            height = dh;
        }
    }

    struct quirc *qr = quirc_new();
    if (!qr || quirc_resize(qr, width, height) < 0) {
        if (qr)
            quirc_destroy(qr);
        stbi_image_free(pixels);
        return false;
    }
    int qw = 0, qh = 0;
    uint8_t *frame = quirc_begin(qr, &qw, &qh);
    if (!frame || qw != width || qh != height) {
        quirc_end(qr);
        quirc_destroy(qr);
        stbi_image_free(pixels);
        return false;
    }
    memcpy(frame, pixels, (size_t)width * (size_t)height);
    stbi_image_free(pixels);
    quirc_end(qr);

    bool found = false;
    char fallback[QUIRC_MAX_PAYLOAD + 1];
    fallback[0] = '\0';
    int count = quirc_count(qr);
    for (int i = 0; i < count; ++i) {
        struct quirc_code code;
        struct quirc_data data;
        quirc_extract(qr, i, &code);
        quirc_decode_error_t err = quirc_decode(&code, &data);
        if (err != QUIRC_SUCCESS || data.payload_len <= 0)
            continue;
        int len = data.payload_len;
        if (len > QUIRC_MAX_PAYLOAD)
            len = QUIRC_MAX_PAYLOAD;
        if (len >= (int)sizeof(fallback))
            len = (int)sizeof(fallback) - 1;
        memcpy(fallback, data.payload, (size_t)len);
        fallback[len] = '\0';
        if (strncmp(fallback, "aroma://", 8) == 0) {
            snprintf(out, out_size, "%s", fallback);
            found = true;
            break;
        }
    }
    if (!found && fallback[0]) {
        snprintf(out, out_size, "%s", fallback);
        found = true;
    }
    quirc_destroy(qr);
    return found;
}


static int jpeg_orientation(const char *path)
{
    static uint8_t b[65536];
    FILE *f = fopen(path, "rb");
    if (!f)
        return 1;
    size_t n = fread(b, 1, sizeof(b), f);
    fclose(f);
    for (size_t i = 0; i + 32 < n; ++i) {
        if (memcmp(b + i, "Exif\0\0", 6))
            continue;
        const uint8_t *t = b + i + 6;
        size_t len = n - i - 6;
        int le = t[0] == 'I';
#define U16(o) (le ? t[o] | t[(o) + 1] << 8 : t[o] << 8 | t[(o) + 1])
        size_t ifd = le ? (size_t)(U16(4)) : (size_t)(U16(6));
        if (ifd + 2 > len)
            return 1;
        int count = U16(ifd);
        for (size_t e = ifd + 2; count-- > 0 && e + 12 <= len; e += 12)
            if ((U16(e)) == 0x0112)
                return U16(e + 8);
#undef U16
        return 1;
    }
    return 1;
}

uint8_t *image_load_rgba(const char *path, int *width, int *height)
{
    int w = 0, h = 0, channels = 0;

    if (!stbi_info(path, &w, &h, &channels) || w <= 0 || h <= 0 ||
        (int64_t)w * h > 50000000)
        return NULL;
    uint8_t *src = stbi_load(path, &w, &h, &channels, 4);
    if (!src)
        return NULL;
    int o = jpeg_orientation(path);
    if (o < 2 || o > 8) {
        *width = w;
        *height = h;
        return src;
    }
    int dw = o >= 5 ? h : w, dh = o >= 5 ? w : h;
    uint8_t *dst = malloc((size_t)dw * dh * 4);
    for (int y = 0; dst && y < dh; ++y)
        for (int x = 0; x < dw; ++x) {
            int sx = o >= 5 ? y : x, sy = o >= 5 ? x : y;
            if (o == 2 || o == 3 || o == 7 || o == 8)
                sx = w - 1 - sx;
            if (o == 3 || o == 4 || o == 6 || o == 7)
                sy = h - 1 - sy;
            memcpy(dst + ((size_t)y * dw + x) * 4, src + ((size_t)sy * w + sx) * 4, 4);
        }
    stbi_image_free(src);
    *width = dw;
    *height = dh;
    return dst;
}
