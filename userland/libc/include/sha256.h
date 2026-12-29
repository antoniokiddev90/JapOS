#ifndef SHA256_H
#define SHA256_H
#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST_SIZE 32
#define SHA256_HEX_SIZE 65
#define PASSWORD_HASH_ITERATIONS 10000
#define PASSWORD_SALT_SIZE 16

struct sha256_ctx {
    uint32_t state[8];
    uint64_t bit_length;
    unsigned char buffer[64];
    size_t buffer_length;
};

void sha256_init(struct sha256_ctx *ctx);
void sha256_update(struct sha256_ctx *ctx, const void *data, size_t length);
void sha256_final(struct sha256_ctx *ctx, unsigned char digest[SHA256_DIGEST_SIZE]);
void sha256(const void *data, size_t length, unsigned char digest[SHA256_DIGEST_SIZE]);
void sha256_hex(const unsigned char digest[SHA256_DIGEST_SIZE], char out[SHA256_HEX_SIZE]);
int password_hash(const char *password, const unsigned char *salt, size_t salt_length,
                  int iterations, char *out, size_t out_size);
int password_verify(const char *stored, const char *password);
#endif
