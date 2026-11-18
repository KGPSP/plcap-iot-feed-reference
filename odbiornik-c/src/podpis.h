/* podpis.h - weryfikacja podpisu IoT Feed (IOT-CONF-013..015). */
#ifndef ODB_PODPIS_H
#define ODB_PODPIS_H

#include <stddef.h>

#include "json.h"
#include "kryptografia.h"

typedef struct {
    const char *kid;
    const kr_klucz *klucz;
} kr_wpis;

int base64url_dekoduj(const char *s, unsigned char *wyj, size_t maks, size_t *dl);
/* 1 = poprawny; 0 = odrzucony, przyczyna w `powod` (jak w wersji Python). */
int podpis_sprawdz(const j_wartosc *feed, const kr_wpis *klucze, size_t n, char *powod, size_t dl_powodu);

#endif
