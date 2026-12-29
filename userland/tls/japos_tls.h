#ifndef JAPOS_TLS_H
#define JAPOS_TLS_H
#include <stddef.h>
#include <sys/types.h>
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#define JAPOS_TLS_DEFAULT_CA_FILE "/etc/ssl/certs/ca-certificates.crt"

struct japos_tls_options {
    const char *ca_file;
    const char *cert_file;
    const char *key_file;
    const char *server_name;
    const char *alpn;
    int insecure;
    int timeout_seconds;
};
struct japos_tls {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    mbedtls_x509_crt ca_chain;
    mbedtls_x509_crt own_cert;
    mbedtls_pk_context own_key;
    const char *alpn_protocols[2];
    int fd;
    int original_flags;
    int connected;
    char error[512];
};
int japos_tls_client_connect(struct japos_tls *tls, int fd,
                             const struct japos_tls_options *options);
int japos_tls_server_accept(struct japos_tls *tls, int fd,
                            const struct japos_tls_options *options);
ssize_t japos_tls_read(struct japos_tls *tls, void *buffer, size_t length);
ssize_t japos_tls_write(struct japos_tls *tls, const void *buffer, size_t length);
int japos_tls_pending(struct japos_tls *tls);
int japos_tls_close_notify(struct japos_tls *tls);
void japos_tls_close(struct japos_tls *tls);
const char *japos_tls_error(struct japos_tls *tls);
const char *japos_tls_version(struct japos_tls *tls);
const char *japos_tls_cipher(struct japos_tls *tls);
const char *japos_tls_alpn(struct japos_tls *tls);
#endif
