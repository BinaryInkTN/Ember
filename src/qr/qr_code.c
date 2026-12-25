#include "qr_code.h"

#include <string.h>

typedef struct QrVersionInfo {
    int ec_per_block;
    int blocks;
    int data_codewords;
} QrVersionInfo;


static const QrVersionInfo VERSION_INFO[11] = {
    {0, 0, 0},
    {10, 1, 16},
    {16, 1, 28},
    {26, 1, 44},
    {18, 2, 64},
    {24, 2, 86},
    {16, 4, 108},
    {18, 4, 124},
    {22, 4, 154},
    {22, 5, 182},
    {26, 5, 216},
};

static const uint8_t ALIGNMENT_POSITIONS[11][4] = {
    {0, 0, 0, 0},
    {0, 0, 0, 0},
    {6, 18, 0, 0},
    {6, 22, 0, 0},
    {6, 26, 0, 0},
    {6, 30, 0, 0},
    {6, 34, 0, 0},
    {6, 22, 38, 0},
    {6, 24, 42, 0},
    {6, 26, 46, 0},
    {6, 28, 50, 0},
};

static const int ALIGNMENT_COUNT[11] = {0, 0, 2, 2, 2, 2, 2, 3, 3, 3, 3};

static uint8_t gf_exp[512];
static uint8_t gf_log[256];
static bool gf_ready = false;

static void gf_init(void)
{
    if (gf_ready)
        return;
    int x = 1;
    for (int i = 0; i < 255; ++i) {
        gf_exp[i] = (uint8_t)x;
        gf_log[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100)
            x ^= 0x11D;
    }
    for (int i = 255; i < 512; ++i)
        gf_exp[i] = gf_exp[i - 255];
    gf_ready = true;
}

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    if (a == 0 || b == 0)
        return 0;
    return gf_exp[(int)gf_log[a] + (int)gf_log[b]];
}

static void rs_remainder(const uint8_t *data, int data_len, int ec_len,
                         uint8_t *out)
{
    uint8_t gen[64];
    uint8_t next[64];
    memset(gen, 0, sizeof(gen));
    gen[0] = 1;
    int gen_len = 1;
    for (int i = 0; i < ec_len; ++i) {
        memset(next, 0, sizeof(next));
        for (int j = 0; j < gen_len; ++j) {
            next[j] ^= gen[j];
            next[j + 1] ^= gf_mul(gen[j], gf_exp[i]);
        }
        memcpy(gen, next, (size_t)(gen_len + 1));
        ++gen_len;
    }
    memset(out, 0, (size_t)ec_len);
    for (int i = 0; i < data_len; ++i) {
        uint8_t factor = data[i] ^ out[0];
        memmove(out, out + 1, (size_t)(ec_len - 1));
        out[ec_len - 1] = 0;
        if (factor == 0)
            continue;
        for (int j = 0; j < ec_len; ++j)
            out[j] ^= gf_mul(gen[j + 1], factor);
    }
}

static void push_bits(uint8_t *bits, int *length, int value, int count)
{
    for (int i = count - 1; i >= 0; --i)
        bits[(*length)++] = (uint8_t)((value >> i) & 1);
}

static int make_data_codewords(const uint8_t *data, int len, int version,
                               uint8_t *out)
{
    const QrVersionInfo *info = &VERSION_INFO[version];
    int total_data = info->data_codewords;
    int capacity_bits = total_data * 8;
    uint8_t bits[216 * 8];
    int bit_len = 0;

    push_bits(bits, &bit_len, 0x4, 4);
    push_bits(bits, &bit_len, len, version <= 9 ? 8 : 16);
    for (int i = 0; i < len; ++i)
        push_bits(bits, &bit_len, data[i], 8);

    int terminator = capacity_bits - bit_len;
    if (terminator > 4)
        terminator = 4;
    push_bits(bits, &bit_len, 0, terminator);
    while (bit_len % 8 != 0)
        push_bits(bits, &bit_len, 0, 1);

    int pad = 0;
    while (bit_len < capacity_bits) {
        push_bits(bits, &bit_len, pad ? 0x11 : 0xEC, 8);
        pad = !pad;
    }

    memset(out, 0, (size_t)total_data);
    for (int i = 0; i < bit_len; ++i) {
        if (bits[i])
            out[i / 8] |= (uint8_t)(0x80 >> (i % 8));
    }
    return total_data;
}

static int interleave_codewords(const uint8_t *data, int data_len,
                                const uint8_t *ec, int ec_per_block,
                                int blocks, uint8_t *out)
{
    int short_len = data_len / blocks;
    int long_len = short_len + 1;
    int num_long = data_len % blocks;
    int num_short = blocks - num_long;
    int start[32];
    int length[32];
    int offset = 0;
    for (int b = 0; b < blocks; ++b) {
        length[b] = b < num_short ? short_len : long_len;
        start[b] = offset;
        offset += length[b];
    }
    int out_len = 0;
    for (int i = 0; i < long_len; ++i) {
        for (int b = 0; b < blocks; ++b) {
            if (i < length[b])
                out[out_len++] = data[start[b] + i];
        }
    }
    for (int i = 0; i < ec_per_block; ++i) {
        for (int b = 0; b < blocks; ++b)
            out[out_len++] = ec[b * ec_per_block + i];
    }
    return out_len;
}

static void set_fn(uint8_t *modules, uint8_t *function, int size, int x, int y,
                   bool dark)
{
    if (x < 0 || y < 0 || x >= size || y >= size)
        return;
    int index = y * size + x;
    modules[index] = dark ? 1 : 0;
    function[index] = 1;
}

static void reserve_fn(uint8_t *function, int size, int x, int y)
{
    if (x < 0 || y < 0 || x >= size || y >= size)
        return;
    function[y * size + x] = 1;
}

static void draw_finder(uint8_t *modules, uint8_t *function, int size, int cx,
                        int cy)
{
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            int ax = dx < 0 ? -dx : dx;
            int ay = dy < 0 ? -dy : dy;
            int dist = ax > ay ? ax : ay;
            bool dark = dist != 2 && dist != 4;
            set_fn(modules, function, size, cx + dx, cy + dy, dark);
        }
    }
}

static void draw_alignment(uint8_t *modules, uint8_t *function, int size,
                           int cx, int cy)
{
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            int ax = dx < 0 ? -dx : dx;
            int ay = dy < 0 ? -dy : dy;
            int dist = ax > ay ? ax : ay;
            set_fn(modules, function, size, cx + dx, cy + dy, dist != 1);
        }
    }
}

static void setup_function_patterns(int version, uint8_t *modules,
                                    uint8_t *function, int size)
{
    memset(modules, 0, (size_t)(size * size));
    memset(function, 0, (size_t)(size * size));

    draw_finder(modules, function, size, 3, 3);
    draw_finder(modules, function, size, size - 4, 3);
    draw_finder(modules, function, size, 3, size - 4);

    for (int i = 8; i < size - 8; ++i) {
        bool dark = (i % 2) == 0;
        set_fn(modules, function, size, i, 6, dark);
        set_fn(modules, function, size, 6, i, dark);
    }

    const uint8_t *positions = ALIGNMENT_POSITIONS[version];
    int count = ALIGNMENT_COUNT[version];
    for (int i = 0; i < count; ++i) {
        for (int j = 0; j < count; ++j) {
            int cx = positions[i];
            int cy = positions[j];
            if ((cx == 6 && cy == 6) ||
                (cx == 6 && cy == size - 7) ||
                (cx == size - 7 && cy == 6))
                continue;
            draw_alignment(modules, function, size, cx, cy);
        }
    }

    set_fn(modules, function, size, 8, size - 8, true);

    for (int i = 0; i <= 8; ++i) {
        reserve_fn(function, size, 8, i);
        reserve_fn(function, size, i, 8);
    }
    for (int i = 0; i < 8; ++i) {
        reserve_fn(function, size, size - 1 - i, 8);
        reserve_fn(function, size, 8, size - 1 - i);
    }
    if (version >= 7) {
        for (int i = 0; i < 18; ++i) {
            int a = size - 11 + i % 3;
            int b = i / 3;
            reserve_fn(function, size, a, b);
            reserve_fn(function, size, b, a);
        }
    }
}

static void place_data(uint8_t *modules, const uint8_t *function, int size,
                       const uint8_t *codewords, int codeword_count)
{
    int total_bits = codeword_count * 8;
    int bit_index = 0;
    bool upward = true;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6)
            right = 5;
        for (int vert = 0; vert < size; ++vert) {
            int y = upward ? size - 1 - vert : vert;
            for (int j = 0; j < 2; ++j) {
                int x = right - j;
                int index = y * size + x;
                if (function[index])
                    continue;
                bool bit = false;
                if (bit_index < total_bits) {
                    bit = ((codewords[bit_index / 8] >>
                            (7 - (bit_index % 8))) &
                           1) != 0;
                }
                modules[index] = bit ? 1 : 0;
                ++bit_index;
            }
        }
        upward = !upward;
    }
}

static bool mask_value(int mask, int x, int y)
{
    switch (mask) {
    case 0:
        return ((x + y) % 2) == 0;
    case 1:
        return (y % 2) == 0;
    case 2:
        return (x % 3) == 0;
    case 3:
        return ((x + y) % 3) == 0;
    case 4:
        return ((y / 2 + x / 3) % 2) == 0;
    case 5:
        return ((x * y) % 2 + (x * y) % 3) == 0;
    case 6:
        return (((x * y) % 2 + (x * y) % 3) % 2) == 0;
    case 7:
        return (((x + y) % 2 + (x * y) % 3) % 2) == 0;
    default:
        return false;
    }
}

static void apply_mask(uint8_t *modules, const uint8_t *function, int size,
                       int mask)
{
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            int index = y * size + x;
            if (!function[index] && mask_value(mask, x, y))
                modules[index] ^= 1;
        }
    }
}

static uint32_t format_bits(int mask)
{
    uint32_t data = (uint32_t)mask;
    uint32_t rem = data;
    for (int i = 0; i < 10; ++i)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    return ((data << 10) | rem) ^ 0x5412;
}

static uint32_t version_bits(int version)
{
    uint32_t rem = (uint32_t)version;
    for (int i = 0; i < 12; ++i)
        rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    return ((uint32_t)version << 12) | rem;
}

static void draw_format_bits(uint8_t *modules, uint8_t *function, int size,
                             int mask)
{
    uint32_t bits = format_bits(mask);
    for (int i = 0; i <= 5; ++i)
        set_fn(modules, function, size, 8, i, (bits >> i) & 1);
    set_fn(modules, function, size, 8, 7, (bits >> 6) & 1);
    set_fn(modules, function, size, 8, 8, (bits >> 7) & 1);
    set_fn(modules, function, size, 7, 8, (bits >> 8) & 1);
    for (int i = 9; i < 15; ++i)
        set_fn(modules, function, size, 14 - i, 8, (bits >> i) & 1);

    for (int i = 0; i < 8; ++i)
        set_fn(modules, function, size, size - 1 - i, 8, (bits >> i) & 1);
    for (int i = 8; i < 15; ++i)
        set_fn(modules, function, size, 8, size - 15 + i, (bits >> i) & 1);
    set_fn(modules, function, size, 8, size - 8, true);
}

static void draw_version_bits(uint8_t *modules, uint8_t *function, int size,
                              int version)
{
    if (version < 7)
        return;
    uint32_t bits = version_bits(version);
    for (int i = 0; i < 18; ++i) {
        int a = size - 11 + i % 3;
        int b = i / 3;
        bool bit = ((bits >> i) & 1) != 0;
        set_fn(modules, function, size, a, b, bit);
        set_fn(modules, function, size, b, a, bit);
    }
}

static int penalty_score(const uint8_t *modules, int size)
{
    int penalty = 0;

    for (int y = 0; y < size; ++y) {
        int run = 1;
        for (int x = 1; x < size; ++x) {
            if (modules[y * size + x] == modules[y * size + x - 1]) {
                ++run;
            } else {
                if (run >= 5)
                    penalty += 3 + (run - 5);
                run = 1;
            }
        }
        if (run >= 5)
            penalty += 3 + (run - 5);
    }
    for (int x = 0; x < size; ++x) {
        int run = 1;
        for (int y = 1; y < size; ++y) {
            if (modules[y * size + x] == modules[(y - 1) * size + x]) {
                ++run;
            } else {
                if (run >= 5)
                    penalty += 3 + (run - 5);
                run = 1;
            }
        }
        if (run >= 5)
            penalty += 3 + (run - 5);
    }

    for (int y = 0; y < size - 1; ++y) {
        for (int x = 0; x < size - 1; ++x) {
            uint8_t value = modules[y * size + x];
            if (value == modules[y * size + x + 1] &&
                value == modules[(y + 1) * size + x] &&
                value == modules[(y + 1) * size + x + 1])
                penalty += 3;
        }
    }

    static const uint8_t pattern[11] = {1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0};
    static const uint8_t pattern_rev[11] = {0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1};
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x <= size - 11; ++x) {
            bool match = true;
            bool match_rev = true;
            for (int i = 0; i < 11; ++i) {
                uint8_t value = modules[y * size + x + i];
                if (value != pattern[i])
                    match = false;
                if (value != pattern_rev[i])
                    match_rev = false;
            }
            if (match || match_rev)
                penalty += 40;
        }
    }
    for (int x = 0; x < size; ++x) {
        for (int y = 0; y <= size - 11; ++y) {
            bool match = true;
            bool match_rev = true;
            for (int i = 0; i < 11; ++i) {
                uint8_t value = modules[(y + i) * size + x];
                if (value != pattern[i])
                    match = false;
                if (value != pattern_rev[i])
                    match_rev = false;
            }
            if (match || match_rev)
                penalty += 40;
        }
    }

    int dark = 0;
    for (int i = 0; i < size * size; ++i)
        dark += modules[i] ? 1 : 0;
    int percent = dark * 100 / (size * size);
    int k = percent > 50 ? (percent - 50) / 5 : (50 - percent) / 5;
    penalty += k * 10;

    return penalty;
}

bool qr_code_encode_limited(const char *text, int max_version, QrCode *qr)
{
    if (!text || !qr || max_version < 1)
        return false;
    if (max_version > 10)
        max_version = 10;
    size_t text_len = strlen(text);
    if (text_len > 213)
        return false;
    gf_init();

    int version = 0;
    for (int v = 1; v <= max_version; ++v) {
        int capacity_bits = VERSION_INFO[v].data_codewords * 8;
        int count_bits = v <= 9 ? 8 : 16;
        int needed_bits = 4 + count_bits + (int)text_len * 8;
        if (needed_bits <= capacity_bits) {
            version = v;
            break;
        }
    }
    if (version == 0)
        return false;

    const QrVersionInfo *info = &VERSION_INFO[version];
    int size = 17 + 4 * version;

    uint8_t data[216];
    uint8_t ec[32 * 32];
    uint8_t codewords[346];
    int data_len = make_data_codewords((const uint8_t *)text, (int)text_len,
                                       version, data);
    int ec_len = info->ec_per_block;
    int short_len = data_len / info->blocks;
    int long_len = short_len + 1;
    int num_long = data_len % info->blocks;
    int num_short = info->blocks - num_long;
    int offset = 0;
    for (int b = 0; b < info->blocks; ++b) {
        int block_len = b < num_short ? short_len : long_len;
        rs_remainder(data + offset, block_len, ec_len, ec + b * ec_len);
        offset += block_len;
    }
    int total_codewords =
        interleave_codewords(data, data_len, ec, ec_len, info->blocks,
                             codewords);

    uint8_t base_modules[QR_CODE_MAX_SIZE * QR_CODE_MAX_SIZE];
    uint8_t function[QR_CODE_MAX_SIZE * QR_CODE_MAX_SIZE];
    setup_function_patterns(version, base_modules, function, size);
    draw_version_bits(base_modules, function, size, version);
    place_data(base_modules, function, size, codewords, total_codewords);

    int best_mask = 0;
    int best_penalty = 0x7FFFFFFF;
    uint8_t best_modules[QR_CODE_MAX_SIZE * QR_CODE_MAX_SIZE];
    for (int mask = 0; mask < 8; ++mask) {
        uint8_t candidate[QR_CODE_MAX_SIZE * QR_CODE_MAX_SIZE];
        memcpy(candidate, base_modules, (size_t)(size * size));
        apply_mask(candidate, function, size, mask);
        draw_format_bits(candidate, function, size, mask);
        int score = penalty_score(candidate, size);
        if (score < best_penalty) {
            best_penalty = score;
            best_mask = mask;
            memcpy(best_modules, candidate, (size_t)(size * size));
        }
    }

    qr->size = size;
    qr->version = version;
    qr->mask = best_mask;
    memset(qr->modules, 0, sizeof(qr->modules));
    memcpy(qr->modules, best_modules, (size_t)(size * size));
    return true;
}

bool qr_code_encode(const char *text, QrCode *qr)
{
    return qr_code_encode_limited(text, 10, qr);
}
