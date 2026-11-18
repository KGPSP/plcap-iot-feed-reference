/* kryptografia_openssl.c - Ed25519, SPKI i SHA-256 przez OpenSSL. */
#include "kryptografia.h"

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <stdio.h>
#include <stdlib.h>

struct kr_klucz {
    EVP_PKEY *pkey;
};

static void hex32(const unsigned char *md, char hex[65]) {
    static const char z[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        hex[2 * i] = z[md[i] >> 4];
        hex[2 * i + 1] = z[md[i] & 15];
    }
    hex[64] = '\0';
}

kr_klucz *kr_klucz_z_pem(const char *pem, size_t dl, char *blad, size_t dlb) {
    BIO *bio = BIO_new_mem_buf(pem, (int)dl);
    EVP_PKEY *pk = bio ? PEM_read_bio_PUBKEY(bio, NULL, NULL, NULL) : NULL;
    BIO_free(bio);
    ERR_clear_error();
    if (!pk) {
        snprintf(blad, dlb, "nieczytelny klucz publiczny PEM");
        return NULL;
    }
    if (EVP_PKEY_id(pk) != EVP_PKEY_ED25519) {
        snprintf(blad, dlb, "klucz nie jest kluczem publicznym Ed25519");
        EVP_PKEY_free(pk);
        return NULL;
    }
    kr_klucz *k = malloc(sizeof *k);
    if (!k) {
        EVP_PKEY_free(pk);
        snprintf(blad, dlb, "brak pamięci");
        return NULL;
    }
    k->pkey = pk;
    return k;
}

void kr_klucz_zwolnij(kr_klucz *k) {
    if (!k) return;
    EVP_PKEY_free(k->pkey);
    free(k);
}

int kr_sha256_hex(const void *dane, size_t dl, char hex[65]) {
    unsigned char md[32];
    unsigned int mdl = 0;
    if (!EVP_Digest(dane, dl, md, &mdl, EVP_sha256(), NULL) || mdl != 32) return -1;
    hex32(md, hex);
    return 0;
}

int kr_odcisk(const kr_klucz *k, char hex[65]) {
    unsigned char *der = NULL;
    int n = i2d_PUBKEY(k->pkey, &der);
    if (n <= 0) return -1;
    int w = kr_sha256_hex(der, (size_t)n, hex);
    OPENSSL_free(der);
    return w;
}

int kr_weryfikuj(const kr_klucz *k, const unsigned char *podpis, size_t dlp, const unsigned char *dane, size_t dl) {
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int w = -1;
    if (!ctx) return -1;
    if (EVP_DigestVerifyInit(ctx, NULL, NULL, NULL, k->pkey) == 1)
        w = EVP_DigestVerify(ctx, podpis, dlp, dane, dl) == 1 ? 1 : 0;
    EVP_MD_CTX_free(ctx);
    ERR_clear_error();
    return w;
}
