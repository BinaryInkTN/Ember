#ifndef AROMA_COMMUNITY_CHAT_QR_SCAN_H
#define AROMA_COMMUNITY_CHAT_QR_SCAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


uint8_t *image_load_rgba(const char *path, int *width, int *height);


bool qr_scan_image_file(const char *path, char *out, size_t out_size);

#endif
