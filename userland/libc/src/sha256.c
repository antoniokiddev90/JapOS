#include <sha256.h>
#include <stdio.h>
#include <string.h>

static const uint32_t round_constants[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};
static uint32_t rotate_right(uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}
static void transform(struct sha256_ctx *ctx, const unsigned char block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotate_right(w[i - 15], 7) ^ rotate_right(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotate_right(w[i - 2], 17) ^ rotate_right(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t temp1 = h + s1 + ch + round_constants[i] + w[i];
        uint32_t s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}
void sha256_init(struct sha256_ctx *ctx) {
    ctx->state[0] = 0x6a09e667;
    ctx->state[1] = 0xbb67ae85;
    ctx->state[2] = 0x3c6ef372;
    ctx->state[3] = 0xa54ff53a;
    ctx->state[4] = 0x510e527f;
    ctx->state[5] = 0x9b05688c;
    ctx->state[6] = 0x1f83d9ab;
    ctx->state[7] = 0x5be0cd19;
    ctx->bit_length = 0;
    ctx->buffer_length = 0;
}
void sha256_update(struct sha256_ctx *ctx, const void *data, size_t length) {
    const unsigned char *p = data;
    ctx->bit_length += (uint64_t)length * 8;
    while (length > 0) {
        size_t room = 64 - ctx->buffer_length;
        size_t take = length < room ? length : room;
        memcpy(ctx->buffer + ctx->buffer_length, p, take);
        ctx->buffer_length += take;
        p += take;
        length -= take;
        if (ctx->buffer_length == 64) {
            transform(ctx, ctx->buffer);
            ctx->buffer_length = 0;
        }
    }
}
void sha256_final(struct sha256_ctx *ctx, unsigned char digest[SHA256_DIGEST_SIZE]) {
    uint64_t bits = ctx->bit_length;
    unsigned char pad = 0x80;
    ctx->buffer[ctx->buffer_length++] = pad;
    if (ctx->buffer_length > 56) {
        while (ctx->buffer_length < 64) ctx->buffer[ctx->buffer_length++] = 0;
        transform(ctx, ctx->buffer);
        ctx->buffer_length = 0;
    }
    while (ctx->buffer_length < 56) ctx->buffer[ctx->buffer_length++] = 0;
    for (int i = 7; i >= 0; i--) ctx->buffer[ctx->buffer_length++] = (unsigned char)(bits >> (i * 8));
    transform(ctx, ctx->buffer);
    for (int i = 0; i < 8; i++) {
        digest[i * 4] = (unsigned char)(ctx->state[i] >> 24);
        digest[i * 4 + 1] = (unsigned char)(ctx->state[i] >> 16);
        digest[i * 4 + 2] = (unsigned char)(ctx->state[i] >> 8);
        digest[i * 4 + 3] = (unsigned char)ctx->state[i];
    }
}
void sha256(const void *data, size_t length, unsigned char digest[SHA256_DIGEST_SIZE]) {
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, data, length);
    sha256_final(&ctx, digest);
}
void sha256_hex(const unsigned char digest[SHA256_DIGEST_SIZE], char out[SHA256_HEX_SIZE]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < SHA256_DIGEST_SIZE; i++) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 15];
    }
    out[64] = 0;
}
static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int decode_hex(const char *text, unsigned char *out, size_t out_size, size_t *out_length) {
    size_t length = strlen(text);
    if (length % 2 != 0 || length / 2 > out_size || length == 0) return -1;
    for (size_t i = 0; i < length / 2; i++) {
        int high = hex_value(text[i * 2]);
        int low = hex_value(text[i * 2 + 1]);
        if (high < 0 || low < 0) return -1;
        out[i] = (unsigned char)((high << 4) | low);
    }
    *out_length = length / 2;
    return 0;
}
static void password_digest(const char *password, const unsigned char *salt,
                            size_t salt_length, int iterations,
                            unsigned char digest[SHA256_DIGEST_SIZE]) {
    struct sha256_ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, salt, salt_length);
    sha256_update(&ctx, password, strlen(password));
    sha256_final(&ctx, digest);
    for (int i = 1; i < iterations; i++) {
        sha256_init(&ctx);
        sha256_update(&ctx, digest, SHA256_DIGEST_SIZE);
        sha256_update(&ctx, salt, salt_length);
        sha256_final(&ctx, digest);
    }
}
int password_hash(const char *password, const unsigned char *salt, size_t salt_length,
                  int iterations, char *out, size_t out_size) {
    if (!password || !salt || salt_length == 0 || salt_length > 64 ||
        iterations < 1 || iterations > 1000000) return -1;
    unsigned char digest[SHA256_DIGEST_SIZE];
    password_digest(password, salt, salt_length, iterations, digest);
    char salt_hex[129];
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < salt_length; i++) {
        salt_hex[i * 2] = hex[salt[i] >> 4];
        salt_hex[i * 2 + 1] = hex[salt[i] & 15];
    }
    salt_hex[salt_length * 2] = 0;
    char digest_hex[SHA256_HEX_SIZE];
    sha256_hex(digest, digest_hex);
    int written = snprintf(out, out_size, "sha256$%d$%s$%s",
                           iterations, salt_hex, digest_hex);
    return written < 0 || (size_t)written >= out_size ? -1 : 0;
}
static int constant_time_equal(const unsigned char *a, const unsigned char *b, size_t length) {
    unsigned char diff = 0;
    for (size_t i = 0; i < length; i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}
int password_verify(const char *stored, const char *password) {
    if (!stored || !password) return 0;
    if (strncmp(stored, "sha256$", 7) != 0) {
        size_t stored_length = strlen(stored);
        size_t password_length = strlen(password);
        size_t length = stored_length > password_length ? stored_length : password_length;
        unsigned char diff = (unsigned char)(stored_length != password_length);
        for (size_t i = 0; i < length; i++) {
            unsigned char a = i < stored_length ? (unsigned char)stored[i] : 0;
            unsigned char b = i < password_length ? (unsigned char)password[i] : 0;
            diff |= (unsigned char)(a ^ b);
        }
        return diff == 0;
    }
    char buffer[512];
    if (strlen(stored) >= sizeof(buffer)) return 0;
    strcpy(buffer, stored);
    char *fields[4];
    int count = 0;
    char *cursor = buffer;
    fields[count++] = cursor;
    for (char *p = buffer; *p && count < 4; p++) {
        if (*p == '$') {
            *p = 0;
            fields[count++] = p + 1;
        }
    }
    if (count != 4) return 0;
    int iterations = 0;
    for (const char *p = fields[1]; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
        iterations = iterations * 10 + (*p - '0');
        if (iterations > 1000000) return 0;
    }
    if (iterations < 1) return 0;
    unsigned char salt[64];
    size_t salt_length = 0;
    unsigned char expected[SHA256_DIGEST_SIZE];
    size_t expected_length = 0;
    if (decode_hex(fields[2], salt, sizeof(salt), &salt_length) != 0 ||
        decode_hex(fields[3], expected, sizeof(expected), &expected_length) != 0 ||
        expected_length != SHA256_DIGEST_SIZE) return 0;
    unsigned char digest[SHA256_DIGEST_SIZE];
    password_digest(password, salt, salt_length, iterations, digest);
    return constant_time_equal(digest, expected, SHA256_DIGEST_SIZE);
}
