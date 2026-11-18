/* podpis.c - Ed25519 nad kanonicznym JSON feedu bez pola "signature". */
#include "podpis.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int wartosc64(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

int base64url_dekoduj(const char *s, unsigned char *w, size_t maks, size_t *dl) {
    size_t n = strlen(s), pad = 0, o = 0;
    unsigned long bufor = 0;
    int bity = 0;
    while (n && s[n - 1] == '=') {
        n--;
        pad++;
    }
    if (pad > 2 || n == 0 || n % 4 == 1) return -1;
    for (size_t i = 0; i < n; i++) {
        int v = wartosc64(s[i]);
        if (v < 0) return -1;
        bufor = (bufor << 6) | (unsigned long)v;
        bity += 6;
        if (bity >= 8) {
            bity -= 8;
            if (o >= maks) return -1;
            w[o++] = (unsigned char)((bufor >> bity) & 0xFF);
        }
    }
    *dl = o;
    return 0;
}

static int odrzuc(char *powod, size_t dlp, const char *tekst) {
    snprintf(powod, dlp, "%s", tekst);
    return 0;
}

int podpis_sprawdz(const j_wartosc *feed, const kr_wpis *klucze, size_t n, char *powod, size_t dlp) {
    /* Klucze przekazuje lokalna konfiguracja po porównaniu odcisku SPKI DER.
       Kanonizacja pomija wyłącznie pole signature na poziomie całego feedu. */
    const j_wartosc *p = j_pole(feed, "signature");
    if (!p || p->typ != J_OBIEKT) return odrzuc(powod, dlp, "brak_podpisu");
    const char *alg = j_tekst(j_pole(p, "alg"));
    if (!alg || strcmp(alg, "Ed25519") != 0) return odrzuc(powod, dlp, "niedozwolony_algorytm");
    const j_wartosc *zakres = j_pole(p, "signedFields");
    if (!zakres || zakres->typ != J_TABLICA || zakres->n_el != 1 || !j_tekst(zakres->el[0]) ||
        strcmp(j_tekst(zakres->el[0]), "feed-without-signature") != 0)
        return odrzuc(powod, dlp, "niedozwolony_zakres_podpisu");
    const char *kid = j_tekst(j_pole(p, "kid"));
    const kr_klucz *klucz = NULL;
    for (size_t i = 0; kid && i < n; i++)
        if (strcmp(klucze[i].kid, kid) == 0) klucz = klucze[i].klucz;
    if (!klucz) {
        snprintf(powod, dlp, "nieznany_kid:%s", kid ? kid : "?");
        return 0;
    }
    const char *wartosc = j_tekst(j_pole(p, "value"));
    unsigned char sig[96];
    size_t dl_sig = 0;
    if (!wartosc || base64url_dekoduj(wartosc, sig, sizeof sig, &dl_sig) || dl_sig != 64)
        return odrzuc(powod, dlp, "zly_format_podpisu");
    j_bufor tresc = {0};
    if (j_kanoniczny_bez(feed, "signature", &tresc)) {
        j_bufor_zwolnij(&tresc);
        return odrzuc(powod, dlp, "zly_format_podpisu");
    }
    int wynik = kr_weryfikuj(klucz, sig, 64, (const unsigned char *)tresc.dane, tresc.dl);
    j_bufor_zwolnij(&tresc);
    if (wynik != 1) return odrzuc(powod, dlp, "podpis_niepoprawny");
    snprintf(powod, dlp, "ok");
    return 1;
}
