/* http.h - pobieranie HTTPS (implementacja libcurl: http_curl.c). */
#ifndef ODB_HTTP_H
#define ODB_HTTP_H

#include <stddef.h>

#define WERSJA_ODBIORNIKA "1.2.0"
#define HTTP_MAKS_ODPOWIEDZ (2 * 1024 * 1024)

typedef struct {
    long status;
    char *cialo;
    size_t dl;
    char content_type[128];
    char etag[256];
    char date[64];
    char retry_after[64];
} http_odp_t;

/* GET z weryfikacją TLS, bez przekierowań, Accept: application/json, gzip. 0 = odpowiedź, -1 = błąd sieci. */
int http_pobierz(void *ctx, const char *url, const char *if_none_match, int timeout_s, http_odp_t *odp, char *blad,
                 size_t dl_bledu);
void http_odp_zwolnij(http_odp_t *o);
int http_jest_json(const http_odp_t *r);
int http_globalny_start(void);

#endif
