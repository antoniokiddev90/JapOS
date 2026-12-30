#include "japos_tls.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "mbedtls/error.h"
#include "psa/crypto.h"

int mbedtls_hardware_poll(void *data, unsigned char *output, size_t length, size_t *output_length) {
    (void)data;
    size_t done = 0;
    while (done < length) {
        ssize_t count = getrandom(output + done, length - done, 0);
        if (count < 0) {
            if (errno == EINTR) continue;
            *output_length = done;
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        if (count == 0) {
            *output_length = done;
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        done += (size_t)count;
    }
    *output_length = done;
    return 0;
}
mbedtls_ms_time_t mbedtls_ms_time(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (mbedtls_ms_time_t)ts.tv_sec * 1000 + (mbedtls_ms_time_t)(ts.tv_nsec / 1000000);
}
static int bio_send(void *context, const unsigned char *buffer, size_t length) {
    struct japos_tls *tls = context;
    ssize_t count = send(tls->fd, buffer, length, MSG_NOSIGNAL);
    if (count < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
        if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_WRITE;
        if (errno == EPIPE || errno == ECONNRESET) return MBEDTLS_ERR_SSL_CONN_EOF;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return (int)count;
}
static int bio_recv(void *context, unsigned char *buffer, size_t length) {
    struct japos_tls *tls = context;
    ssize_t count = recv(tls->fd, buffer, length, 0);
    if (count < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
        if (errno == EINTR) return MBEDTLS_ERR_SSL_WANT_READ;
        if (errno == ECONNRESET) return MBEDTLS_ERR_SSL_CONN_EOF;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return (int)count;
}
static void set_error(struct japos_tls *tls, const char *action, int code) {
    char detail[256];
    mbedtls_strerror(code, detail, sizeof(detail));
    snprintf(tls->error, sizeof(tls->error), "%s: %s (-0x%04x)", action, detail,
             (unsigned int)-code);
}
static void set_verify_error(struct japos_tls *tls, uint32_t flags) {
    char detail[384];
    mbedtls_x509_crt_verify_info(detail, sizeof(detail), "", flags);
    size_t length = strlen(detail);
    while (length && (detail[length - 1] == '\n' || detail[length - 1] == ' ')) {
        detail[--length] = 0;
    }
    snprintf(tls->error, sizeof(tls->error), "certificate verification failed: %s", detail);
}
static int tls_prepare(struct japos_tls *tls, int fd, int endpoint,
                       const struct japos_tls_options *options) {
    memset(tls, 0, sizeof(*tls));
    tls->fd = fd;
    tls->original_flags = fcntl(fd, F_GETFL, 0);
    if (tls->original_flags >= 0) fcntl(fd, F_SETFL, tls->original_flags | O_NONBLOCK);
    mbedtls_ssl_init(&tls->ssl);
    mbedtls_ssl_config_init(&tls->config);
    mbedtls_ctr_drbg_init(&tls->drbg);
    mbedtls_entropy_init(&tls->entropy);
    mbedtls_x509_crt_init(&tls->ca_chain);
    mbedtls_x509_crt_init(&tls->own_cert);
    mbedtls_pk_init(&tls->own_key);
    psa_status_t psa_status = psa_crypto_init();
    if (psa_status != PSA_SUCCESS) {
        snprintf(tls->error, sizeof(tls->error), "PSA crypto initialization failed: %d",
                 (int)psa_status);
        return -1;
    }
    static const unsigned char personalization[] = "JapOS mbedTLS";
    int result = mbedtls_ctr_drbg_seed(&tls->drbg, mbedtls_entropy_func, &tls->entropy,
                                       personalization, sizeof(personalization) - 1);
    if (result != 0) {
        set_error(tls, "entropy seeding failed", result);
        return -1;
    }
    result = mbedtls_ssl_config_defaults(&tls->config, endpoint,
                                         MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
    if (result != 0) {
        set_error(tls, "TLS configuration failed", result);
        return -1;
    }
    mbedtls_ssl_conf_rng(&tls->config, mbedtls_ctr_drbg_random, &tls->drbg);
    mbedtls_ssl_conf_min_tls_version(&tls->config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&tls->config, MBEDTLS_SSL_VERSION_TLS1_3);
    if (options && options->alpn) {
        tls->alpn_protocols[0] = options->alpn;
        tls->alpn_protocols[1] = NULL;
        result = mbedtls_ssl_conf_alpn_protocols(&tls->config, tls->alpn_protocols);
        if (result != 0) {
            set_error(tls, "ALPN configuration failed", result);
            return -1;
        }
    }
    return 0;
}
static int tls_handshake(struct japos_tls *tls, const struct japos_tls_options *options) {
    int result = mbedtls_ssl_setup(&tls->ssl, &tls->config);
    if (result != 0) {
        set_error(tls, "TLS setup failed", result);
        return -1;
    }
    if (options && options->server_name) {
        result = mbedtls_ssl_set_hostname(&tls->ssl, options->server_name);
        if (result != 0) {
            set_error(tls, "TLS server name configuration failed", result);
            return -1;
        }
    }
    mbedtls_ssl_set_bio(&tls->ssl, tls, bio_send, bio_recv, NULL);
    int timeout_seconds = options && options->timeout_seconds > 0 ? options->timeout_seconds : 15;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        result = mbedtls_ssl_handshake(&tls->ssl);
        if (result == 0) break;
        if (result != MBEDTLS_ERR_SSL_WANT_READ && result != MBEDTLS_ERR_SSL_WANT_WRITE) {
            uint32_t flags = mbedtls_ssl_get_verify_result(&tls->ssl);
            if (flags != 0 && flags != (uint32_t)-1 &&
                flags != MBEDTLS_X509_BADCERT_SKIP_VERIFY) {
                set_verify_error(tls, flags);
            } else {
                set_error(tls, "TLS handshake failed", result);
            }
            return -1;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (long)(now.tv_sec - start.tv_sec);
        if (elapsed >= timeout_seconds) {
            snprintf(tls->error, sizeof(tls->error), "TLS handshake timed out");
            return -1;
        }
        struct pollfd wait_fd;
        wait_fd.fd = tls->fd;
        wait_fd.events = result == MBEDTLS_ERR_SSL_WANT_WRITE ? POLLOUT : POLLIN;
        wait_fd.revents = 0;
        poll(&wait_fd, 1, 100);
    }
    tls->connected = 1;
    return 0;
}
int japos_tls_client_connect(struct japos_tls *tls, int fd,
                             const struct japos_tls_options *options) {
    if (tls_prepare(tls, fd, MBEDTLS_SSL_IS_CLIENT, options) != 0) return -1;
    if (options && options->insecure) {
        mbedtls_ssl_conf_authmode(&tls->config, MBEDTLS_SSL_VERIFY_NONE);
    } else {
        const char *ca_file = options && options->ca_file ? options->ca_file
                                                           : JAPOS_TLS_DEFAULT_CA_FILE;
        int result = mbedtls_x509_crt_parse_file(&tls->ca_chain, ca_file);
        if (result < 0) {
            char detail[256];
            mbedtls_strerror(result, detail, sizeof(detail));
            snprintf(tls->error, sizeof(tls->error), "cannot load CA file %s: %s", ca_file,
                     detail);
            return -1;
        }
        mbedtls_ssl_conf_authmode(&tls->config, MBEDTLS_SSL_VERIFY_REQUIRED);
        mbedtls_ssl_conf_ca_chain(&tls->config, &tls->ca_chain, NULL);
    }
    if (options && options->cert_file && options->key_file) {
        int result = mbedtls_x509_crt_parse_file(&tls->own_cert, options->cert_file);
        if (result != 0) {
            set_error(tls, "cannot load client certificate", result);
            return -1;
        }
        result = mbedtls_pk_parse_keyfile(&tls->own_key, options->key_file, NULL,
                                          mbedtls_ctr_drbg_random, &tls->drbg);
        if (result != 0) {
            set_error(tls, "cannot load client private key", result);
            return -1;
        }
        result = mbedtls_ssl_conf_own_cert(&tls->config, &tls->own_cert, &tls->own_key);
        if (result != 0) {
            set_error(tls, "cannot configure client certificate", result);
            return -1;
        }
    }
    return tls_handshake(tls, options);
}
int japos_tls_server_accept(struct japos_tls *tls, int fd,
                            const struct japos_tls_options *options) {
    if (!options || !options->cert_file || !options->key_file) {
        memset(tls, 0, sizeof(*tls));
        tls->fd = fd;
        snprintf(tls->error, sizeof(tls->error),
                 "TLS server requires a certificate file and a private key file");
        return -1;
    }
    if (tls_prepare(tls, fd, MBEDTLS_SSL_IS_SERVER, options) != 0) return -1;
    int result = mbedtls_x509_crt_parse_file(&tls->own_cert, options->cert_file);
    if (result != 0) {
        set_error(tls, "cannot load server certificate", result);
        return -1;
    }
    result = mbedtls_pk_parse_keyfile(&tls->own_key, options->key_file, NULL,
                                      mbedtls_ctr_drbg_random, &tls->drbg);
    if (result != 0) {
        set_error(tls, "cannot load server private key", result);
        return -1;
    }
    mbedtls_ssl_conf_authmode(&tls->config, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_ca_chain(&tls->config, &tls->own_cert, NULL);
    result = mbedtls_ssl_conf_own_cert(&tls->config, &tls->own_cert, &tls->own_key);
    if (result != 0) {
        set_error(tls, "cannot configure server certificate", result);
        return -1;
    }
    return tls_handshake(tls, NULL);
}
ssize_t japos_tls_read(struct japos_tls *tls, void *buffer, size_t length) {
    for (;;) {
        int result = mbedtls_ssl_read(&tls->ssl, buffer, length);
        if (result > 0) return result;
        if (result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) {
            errno = EAGAIN;
            return -1;
        }
        if (result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || result == 0) return 0;
        if (result == MBEDTLS_ERR_SSL_CONN_EOF) return 0;
        set_error(tls, "TLS read failed", result);
        errno = EIO;
        return -1;
    }
}
ssize_t japos_tls_write(struct japos_tls *tls, const void *buffer, size_t length) {
    const unsigned char *data = buffer;
    size_t done = 0;
    while (done < length) {
        int result = mbedtls_ssl_write(&tls->ssl, data + done, length - done);
        if (result > 0) {
            done += (size_t)result;
            continue;
        }
        if (result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) {
            struct pollfd wait_fd;
            wait_fd.fd = tls->fd;
            wait_fd.events = result == MBEDTLS_ERR_SSL_WANT_WRITE ? POLLOUT : POLLIN;
            wait_fd.revents = 0;
            if (poll(&wait_fd, 1, 10000) <= 0) {
                if (done) return (ssize_t)done;
                errno = EAGAIN;
                return -1;
            }
            continue;
        }
        set_error(tls, "TLS write failed", result);
        errno = EIO;
        return done ? (ssize_t)done : -1;
    }
    return (ssize_t)done;
}
int japos_tls_pending(struct japos_tls *tls) {
    return mbedtls_ssl_get_bytes_avail(&tls->ssl) > 0;
}
int japos_tls_close_notify(struct japos_tls *tls) {
    if (!tls->connected) return 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        int result = mbedtls_ssl_close_notify(&tls->ssl);
        if (result != MBEDTLS_ERR_SSL_WANT_READ && result != MBEDTLS_ERR_SSL_WANT_WRITE) {
            return result == 0 ? 0 : -1;
        }
    }
    return -1;
}
void japos_tls_close(struct japos_tls *tls) {
    japos_tls_close_notify(tls);
    mbedtls_ssl_free(&tls->ssl);
    mbedtls_ssl_config_free(&tls->config);
    mbedtls_ctr_drbg_free(&tls->drbg);
    mbedtls_entropy_free(&tls->entropy);
    mbedtls_x509_crt_free(&tls->ca_chain);
    mbedtls_x509_crt_free(&tls->own_cert);
    mbedtls_pk_free(&tls->own_key);
    if (tls->original_flags >= 0) fcntl(tls->fd, F_SETFL, tls->original_flags);
    tls->connected = 0;
}
const char *japos_tls_error(struct japos_tls *tls) {
    return tls->error[0] ? tls->error : "unknown TLS error";
}
const char *japos_tls_version(struct japos_tls *tls) {
    return mbedtls_ssl_get_version(&tls->ssl);
}
const char *japos_tls_cipher(struct japos_tls *tls) {
    return mbedtls_ssl_get_ciphersuite(&tls->ssl);
}
const char *japos_tls_alpn(struct japos_tls *tls) {
    const char *alpn = mbedtls_ssl_get_alpn_protocol(&tls->ssl);
    return alpn ? alpn : "";
}
