#ifndef AROMA_COMMUNITY_CHAT_QR_CODE_H
#define AROMA_COMMUNITY_CHAT_QR_CODE_H

#include <stdbool.h>
#include <stdint.h>

#define QR_CODE_MAX_SIZE 57

typedef struct QrCode {
    int size;
    int version;
    int mask;
    uint8_t modules[QR_CODE_MAX_SIZE * QR_CODE_MAX_SIZE];
} QrCode;


bool qr_code_encode(const char *text, QrCode *qr);


bool qr_code_encode_limited(const char *text, int max_version, QrCode *qr);

#endif
