/*
 * kryptografia.h - interfejs operacji kryptograficznych.
 * Implementacja dla Linuksa: kryptografia_openssl.c (OpenSSL 1.1.1+ / 3.x).
 * Port na mikrokontroler: podmienić implementację (np. mbedTLS, Monocypher) bez zmian w rdzeniu.
 */
#ifndef ODB_KRYPTOGRAFIA_H
#define ODB_KRYPTOGRAFIA_H

#include <stddef.h>

typedef struct kr_klucz kr_klucz;

/* Klucz publiczny Ed25519 z PEM (SPKI). Inny typ klucza = błąd. */
kr_klucz *kr_klucz_z_pem(const char *pem, size_t dl, char *blad, size_t dl_bledu);
void kr_klucz_zwolnij(kr_klucz *k);
/* SHA-256 nad bajtami SPKI DER, hex (tak liczy fingerprintSha256 serwer). 0 = ok. */
int kr_odcisk(const kr_klucz *k, char hex[65]);
/* 1 = podpis poprawny, 0 = niepoprawny, -1 = błąd. */
int kr_weryfikuj(const kr_klucz *k, const unsigned char *podpis, size_t dl_podpisu, const unsigned char *dane,
                 size_t dl);
/* SHA-256 bufora, hex. 0 = ok. */
int kr_sha256_hex(const void *dane, size_t dl, char hex[65]);

#endif
