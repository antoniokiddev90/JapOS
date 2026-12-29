# Mbed TLS port for JapOS

This directory vendors Mbed TLS 3.6.8 for the JapOS userland.

- Upstream release: https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8
- Release archive: `mbedtls-3.6.8.tar.bz2`
- SHA-256: `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b`
- License used by JapOS: Apache License, Version 2.0
- Upstream license text: `LICENSE` in this directory

Mbed TLS is dual licensed under Apache-2.0 OR GPL-2.0-or-later. JapOS uses
it under Apache-2.0. The upstream `include` and `library` files in this
directory are unmodified, including their copyright and SPDX notices.

JapOS-specific integration lives outside the upstream files:

- `configs/japos_config.h` selects TLS 1.2 and TLS 1.3, X.509 and PEM parsing,
  PSA Crypto, CTR-DRBG and hardware entropy polling. DTLS, the Mbed TLS
  socket layer, timing and PSA persistent storage are disabled.
- `userland/tls/japos_tls.c` provides `mbedtls_hardware_poll` on top of the
  JapOS `getrandom` system call, `mbedtls_ms_time` on top of
  `clock_gettime(CLOCK_MONOTONIC)`, and socket BIO callbacks for `wget` and
  `nc`.
- `kernel/lib/random.c` provides the kernel ChaCha20 CSPRNG behind
  `getrandom`, `/dev/random` and `/dev/urandom`, seeded from RDSEED/RDRAND
  when the CPU provides them and from timing jitter.
- The default CA bundle is `/etc/ssl/certs/ca-certificates.crt`.

Only `wget` and `nc` link `build/libmbedtls.a`, so the other utilities keep
their previous size.
