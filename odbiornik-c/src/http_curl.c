/* http_curl.c */
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "http.h"
#include "json.h"

#define USER_AGENT "odbiornik-iot-feed-c-wariant-a/" WERSJA_ODBIORNIKA

int http_globalny_start(void) {
    return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? 0 : -1;
}

void http_odp_zwolnij(http_odp_t *o) {
    free(o->cialo);
    memset(o, 0, sizeof *o);
}

int http_jest_json(const http_odp_t *r) {
    const char *t = r->content_type;
    size_t n = strcspn(t, ";");
    while (n && (t[n - 1] == ' ' || t[n - 1] == '\t')) n--;
    return n == 16 && strncasecmp(t, "application/json", 16) == 0;
}

typedef struct {
    j_bufor cialo;
    http_odp_t *odp;
    int za_duzo;
} kontekst_t;

static size_t na_dane(char *dane, size_t r, size_t n, void *k) {
    kontekst_t *kt = k;
    if (kt->cialo.dl + r * n > HTTP_MAKS_ODPOWIEDZ || j_bufor_dopisz(&kt->cialo, dane, r * n)) {
        kt->za_duzo = 1;
        return 0;
    }
    return r * n;
}

static void kopiuj_wartosc(const char *w, size_t n, char *wyj, size_t dl) {
    while (n && (*w == ' ' || *w == '\t')) {
        w++;
        n--;
    }
    while (n && (w[n - 1] == '\r' || w[n - 1] == '\n' || w[n - 1] == ' ')) n--;
    if (n >= dl) n = dl - 1;
    memcpy(wyj, w, n);
    wyj[n] = '\0';
}

static size_t na_naglowek(char *linia, size_t r, size_t n, void *k) {
    kontekst_t *kt = k;
    size_t dl = r * n;
    struct {
        const char *nazwa;
        char *pole;
        size_t rozmiar;
    } pola[] = {{"content-type:", kt->odp->content_type, sizeof kt->odp->content_type},
                {"etag:", kt->odp->etag, sizeof kt->odp->etag},
                {"date:", kt->odp->date, sizeof kt->odp->date},
                {"retry-after:", kt->odp->retry_after, sizeof kt->odp->retry_after}};
    for (size_t i = 0; i < sizeof pola / sizeof *pola; i++) {
        size_t nl = strlen(pola[i].nazwa);
        if (dl > nl && strncasecmp(linia, pola[i].nazwa, nl) == 0)
            kopiuj_wartosc(linia + nl, dl - nl, pola[i].pole, pola[i].rozmiar);
    }
    return dl;
}

int http_pobierz(void *ctx, const char *url, const char *inm, int timeout_s, http_odp_t *odp, char *blad,
                 size_t dlb) {
    /* Warstwa transportu odczytuje status, Date, ETag i Retry-After. Kwalifikacja
       podpisanej treści oraz decyzja o użyciu ETag należą do odbiornik.c. */
    CURL *c = curl_easy_init();
    struct curl_slist *nagl = NULL;
    kontekst_t kt;
    char warunek[300];
    CURLcode e;
    (void)ctx;
    memset(odp, 0, sizeof *odp);
    memset(&kt, 0, sizeof kt);
    kt.odp = odp;
    if (!c) {
        snprintf(blad, dlb, "curl_easy_init");
        return -1;
    }
    nagl = curl_slist_append(nagl, "Accept: application/json");
    if (inm && inm[0]) {
        snprintf(warunek, sizeof warunek, "If-None-Match: %s", inm);
        nagl = curl_slist_append(nagl, warunek);
    }
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, nagl);
    curl_easy_setopt(c, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L); /* przekierowanie = błąd konfiguracji */
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, (long)timeout_s);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, (long)timeout_s);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "gzip");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, na_dane);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &kt);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, na_naglowek);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &kt);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https,http");
#else
    curl_easy_setopt(c, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTPS | CURLPROTO_HTTP));
#endif
    e = curl_easy_perform(c);
    if (e == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &odp->status);
    curl_slist_free_all(nagl);
    curl_easy_cleanup(c);
    if (e != CURLE_OK) {
        snprintf(blad, dlb, "%s", kt.za_duzo ? "odpowiedź przekracza limit rozmiaru" : curl_easy_strerror(e));
        j_bufor_zwolnij(&kt.cialo);
        memset(odp, 0, sizeof *odp);
        return -1;
    }
    if (!kt.cialo.dane) j_bufor_dopisz(&kt.cialo, "", 0);
    odp->cialo = kt.cialo.dane;
    odp->dl = kt.cialo.dl;
    return 0;
}
