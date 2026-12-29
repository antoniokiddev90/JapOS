#include "kernel.h"

static uint32_t chacha_key[8];
static uint32_t chacha_nonce[3];
static uint32_t chacha_counter;
static uint8_t random_buffer[64];
static size_t random_buffer_used = 64;
static int random_ready;
static int random_hardware;
static uint64_t random_bytes_since_reseed;

static uint32_t rotate_left(uint32_t value, int bits) {
    return (value << bits) | (value >> (32 - bits));
}
static void quarter_round(uint32_t state[16], int a, int b, int c, int d) {
    state[a] += state[b];
    state[d] ^= state[a];
    state[d] = rotate_left(state[d], 16);
    state[c] += state[d];
    state[b] ^= state[c];
    state[b] = rotate_left(state[b], 12);
    state[a] += state[b];
    state[d] ^= state[a];
    state[d] = rotate_left(state[d], 8);
    state[c] += state[d];
    state[b] ^= state[c];
    state[b] = rotate_left(state[b], 7);
}
static void chacha_block(const uint32_t key[8], const uint32_t nonce[3],
                         uint32_t counter, uint8_t output[64]) {
    uint32_t state[16];
    uint32_t working[16];
    state[0] = 0x61707865;
    state[1] = 0x3320646e;
    state[2] = 0x79622d32;
    state[3] = 0x6b206574;
    for (int i = 0; i < 8; i++) state[4 + i] = key[i];
    state[12] = counter;
    for (int i = 0; i < 3; i++) state[13 + i] = nonce[i];
    for (int i = 0; i < 16; i++) working[i] = state[i];
    for (int round = 0; round < 10; round++) {
        quarter_round(working, 0, 4, 8, 12);
        quarter_round(working, 1, 5, 9, 13);
        quarter_round(working, 2, 6, 10, 14);
        quarter_round(working, 3, 7, 11, 15);
        quarter_round(working, 0, 5, 10, 15);
        quarter_round(working, 1, 6, 11, 12);
        quarter_round(working, 2, 7, 8, 13);
        quarter_round(working, 3, 4, 9, 14);
    }
    for (int i = 0; i < 16; i++) {
        uint32_t value = working[i] + state[i];
        output[i * 4] = (uint8_t)value;
        output[i * 4 + 1] = (uint8_t)(value >> 8);
        output[i * 4 + 2] = (uint8_t)(value >> 16);
        output[i * 4 + 3] = (uint8_t)(value >> 24);
    }
}
static uint32_t sha256_rotate(uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}
static void sha256_hash(const uint8_t *data, size_t length, uint8_t digest[32]) {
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
    uint32_t state[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                          0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    uint64_t bit_length = (uint64_t)length * 8;
    size_t padded_length = ((length + 9 + 63) / 64) * 64;
    for (size_t block = 0; block < padded_length; block += 64) {
        uint32_t words[64];
        for (int i = 0; i < 16; i++) {
            uint32_t word = 0;
            for (int j = 0; j < 4; j++) {
                size_t index = block + (size_t)i * 4 + (size_t)j;
                uint8_t byte = 0;
                if (index < length) byte = data[index];
                else if (index == length) byte = 0x80;
                else if (index >= padded_length - 8) {
                    int shift = (int)(padded_length - 1 - index) * 8;
                    byte = (uint8_t)(bit_length >> shift);
                }
                word = (word << 8) | byte;
            }
            words[i] = word;
        }
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = sha256_rotate(words[i - 15], 7) ^ sha256_rotate(words[i - 15], 18) ^
                          (words[i - 15] >> 3);
            uint32_t s1 = sha256_rotate(words[i - 2], 17) ^ sha256_rotate(words[i - 2], 19) ^
                          (words[i - 2] >> 10);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; i++) {
            uint32_t sum1 = sha256_rotate(e, 6) ^ sha256_rotate(e, 11) ^ sha256_rotate(e, 25);
            uint32_t choose = (e & f) ^ (~e & g);
            uint32_t temp1 = h + sum1 + choose + round_constants[i] + words[i];
            uint32_t sum0 = sha256_rotate(a, 2) ^ sha256_rotate(a, 13) ^ sha256_rotate(a, 22);
            uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = sum0 + majority;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }
    for (int i = 0; i < 8; i++) {
        digest[i * 4] = (uint8_t)(state[i] >> 24);
        digest[i * 4 + 1] = (uint8_t)(state[i] >> 16);
        digest[i * 4 + 2] = (uint8_t)(state[i] >> 8);
        digest[i * 4 + 3] = (uint8_t)state[i];
    }
}
static void cpuid_leaf(uint32_t leaf, uint32_t subleaf, uint32_t *eax, uint32_t *ebx,
                       uint32_t *ecx, uint32_t *edx) {
    __asm__ volatile("cpuid" : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                     : "a"(leaf), "c"(subleaf));
}
static int hardware_random64(uint64_t *value, int use_rdseed) {
    for (int attempt = 0; attempt < 100; attempt++) {
        uint8_t success;
        if (use_rdseed) {
            __asm__ volatile("rdseed %0; setc %1" : "=r"(*value), "=qm"(success));
        } else {
            __asm__ volatile("rdrand %0; setc %1" : "=r"(*value), "=qm"(success));
        }
        if (success) return 1;
    }
    return 0;
}
static size_t collect_seed(uint8_t seed[256]) {
    size_t used = 0;
    uint32_t eax, ebx, ecx, edx;
    cpuid_leaf(0, 0, &eax, &ebx, &ecx, &edx);
    uint32_t max_leaf = eax;
    int has_rdrand = 0;
    int has_rdseed = 0;
    if (max_leaf >= 1) {
        cpuid_leaf(1, 0, &eax, &ebx, &ecx, &edx);
        has_rdrand = (ecx & (1U << 30)) != 0;
    }
    if (max_leaf >= 7) {
        cpuid_leaf(7, 0, &eax, &ebx, &ecx, &edx);
        has_rdseed = (ebx & (1U << 18)) != 0;
    }
    if (has_rdseed || has_rdrand) {
        for (int i = 0; i < 8; i++) {
            uint64_t value = 0;
            if (hardware_random64(&value, has_rdseed) ||
                (has_rdseed && has_rdrand && hardware_random64(&value, 0))) {
                memcpy(seed + used, &value, 8);
                used += 8;
                random_hardware = 1;
            }
        }
    }
    uint64_t previous = rdtsc();
    for (int i = 0; i < 512 && used + 8 <= 256; i++) {
        uint64_t now = rdtsc();
        uint64_t delta = now - previous;
        previous = now;
        uint64_t mixed = delta ^ (now << 17) ^ (now >> 23) ^ tick_count;
        if ((i & 15) == 0) {
            memcpy(seed + used, &mixed, 8);
            used += 8;
        }
        for (volatile int spin = 0; spin < (int)(delta & 63); spin++) {
        }
    }
    uint64_t extras[8];
    extras[0] = rdtsc();
    extras[1] = tick_count;
    extras[2] = (uint64_t)wall_time_seconds();
    extras[3] = boot_info.info_addr;
    extras[4] = boot_info.initrd_start ^ boot_info.initrd_end;
    extras[5] = boot_info.mem_total_kb;
    extras[6] = (uint64_t)(uintptr_t)&seed;
    extras[7] = pmm_free_pages() ^ (pmm_total_pages() << 21);
    for (int i = 0; i < 8 && used + 8 <= 256; i++) {
        memcpy(seed + used, &extras[i], 8);
        used += 8;
    }
    return used;
}
static void random_reseed(const uint8_t *extra, size_t extra_length) {
    uint8_t seed[256];
    size_t seed_length = collect_seed(seed);
    uint8_t material[256 + 32 + 64];
    size_t material_length = 0;
    memcpy(material, seed, seed_length);
    material_length += seed_length;
    if (random_ready) {
        memcpy(material + material_length, chacha_key, 32);
        material_length += 32;
    }
    if (extra && extra_length) {
        size_t take = extra_length > 64 ? 64 : extra_length;
        memcpy(material + material_length, extra, take);
        material_length += take;
    }
    uint8_t digest[32];
    sha256_hash(material, material_length, digest);
    memcpy(chacha_key, digest, 32);
    uint8_t nonce_digest[32];
    sha256_hash(digest, 32, nonce_digest);
    memcpy(chacha_nonce, nonce_digest, 12);
    chacha_counter = 0;
    random_buffer_used = 64;
    random_bytes_since_reseed = 0;
    random_ready = 1;
    memset(seed, 0, sizeof(seed));
    memset(material, 0, sizeof(material));
    memset(digest, 0, sizeof(digest));
    memset(nonce_digest, 0, sizeof(nonce_digest));
}
void random_init(void) {
    random_reseed(NULL, 0);
    if (random_hardware) {
        kprintf("random: ChaCha20 CSPRNG seeded from RDSEED/RDRAND and jitter\n");
    } else {
        kprintf("random: ChaCha20 CSPRNG seeded from jitter, no RDSEED/RDRAND on this CPU\n");
    }
}
int random_source_hardware(void) {
    if (!random_ready) random_init();
    return random_hardware;
}
void random_mix(const void *data, size_t length) {
    if (!random_ready) random_init();
    random_reseed(data, length);
}
void random_bytes(void *buffer, size_t length) {
    if (!random_ready) random_init();
    uint8_t *output = buffer;
    size_t done = 0;
    while (done < length) {
        if (random_buffer_used >= 64) {
            if (random_bytes_since_reseed >= 1048576) random_reseed(NULL, 0);
            chacha_block(chacha_key, chacha_nonce, chacha_counter++, random_buffer);
            random_buffer_used = 0;
            if (chacha_counter == 0) random_reseed(NULL, 0);
        }
        size_t available = 64 - random_buffer_used;
        size_t take = length - done < available ? length - done : available;
        memcpy(output + done, random_buffer + random_buffer_used, take);
        random_buffer_used += take;
        done += take;
        random_bytes_since_reseed += take;
    }
}
