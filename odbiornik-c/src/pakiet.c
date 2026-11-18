/* pakiet.c */
#include "pakiet.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"
#include "kryptografia.h"

static int czytaj(const char *sciezka, unsigned char **dane, size_t *dl) {
    FILE *f = fopen(sciezka, "rb");
    j_bufor b = {0};
    char kawalek[65536];
    size_t n;
    if (!f) return -1;
    while ((n = fread(kawalek, 1, sizeof kawalek, f)) > 0)
        if (j_bufor_dopisz(&b, kawalek, n)) {
            fclose(f);
            j_bufor_zwolnij(&b);
            return -1;
        }
    fclose(f);
    if (!b.dane && j_bufor_dopisz(&b, "", 0)) return -1;
    *dane = (unsigned char *)b.dane;
    *dl = b.dl;
    return 0;
}

int pakiet_wczytaj(const char *manifest, pakiet_t *p, char *blad, size_t dlb) {
    unsigned char *dane = NULL;
    size_t dl = 0;
    char bl[160], katalog[K_SCIEZKA];
    memset(p, 0, sizeof *p);
    snprintf(katalog, sizeof katalog, "%s", manifest);
    char *u = strrchr(katalog, '/');
    if (u) *u = '\0';
    else strcpy(katalog, ".");
    if (czytaj(manifest, &dane, &dl)) {
        snprintf(blad, dlb, "brak manifestu pakietu audio %s", manifest);
        return -1;
    }
    j_wartosc *m = j_parsuj((const char *)dane, dl, bl, sizeof bl);
    free(dane);
    const j_wartosc *funkcje = j_pole(m, "funkcje");
    if (!m || !j_tekst(j_pole(m, "wersja")) || !funkcje || funkcje->typ != J_OBIEKT || funkcje->n_par == 0 ||
        funkcje->n_par > PAKIET_MAKS_FUNKCJI) {
        snprintf(blad, dlb, "manifest %s nieczytelny (wymagane: wersja, funkcje)", manifest);
        j_zwolnij(m);
        return -1;
    }
    snprintf(p->wersja, sizeof p->wersja, "%s", j_tekst(j_pole(m, "wersja")));
    for (size_t i = 0; i < funkcje->n_par; i++) {
        const j_wartosc *w = funkcje->pary[i].w;
        pakiet_wpis *e = &p->wpisy[i];
        long long fs = 0, kanaly = 0;
        const char *nazwa = j_tekst(j_pole(w, "plik")), *sha = j_tekst(j_pole(w, "sha256")),
                   *format = j_tekst(j_pole(w, "format"));
        if (!nazwa || !nazwa[0] || strchr(nazwa, '/') || strcmp(nazwa, "..") == 0 || !sha || strlen(sha) != 64 ||
            !format || strlen(format) >= sizeof e->format || !j_calkowita(j_pole(w, "rozmiar"), &e->rozmiar) ||
            !j_calkowita(j_pole(w, "fs"), &fs) || !j_calkowita(j_pole(w, "kanaly"), &kanaly) ||
            !j_calkowita(j_pole(w, "czas_ms"), &e->czas_ms) || strlen(funkcje->pary[i].klucz) >= sizeof e->funkcja) {
            snprintf(blad, dlb, "manifest: niepoprawny wpis funkcji %s", funkcje->pary[i].klucz);
            j_zwolnij(m);
            return -1;
        }
        strcpy(e->funkcja, funkcje->pary[i].klucz);
        snprintf(e->nazwa, sizeof e->nazwa, "%s", nazwa);
        snprintf(e->sciezka, sizeof e->sciezka, "%s/%s", katalog, nazwa);
        for (int c = 0; c < 64; c++) e->sha256[c] = (char)((sha[c] >= 'A' && sha[c] <= 'F') ? sha[c] - 'A' + 'a' : sha[c]);
        e->sha256[64] = '\0';
        strcpy(e->format, format);
        e->fs = (int)fs;
        e->kanaly = (int)kanaly;
        p->n++;
    }
    j_zwolnij(m);
    return 0;
}

int pakiet_sprawdz(const pakiet_t *p, const char *funkcja, int wymagaj_180, pakiet_plik *pp, char *prz, size_t dlp) {
    /* Funkcja pochodzi z lokalnego mapowania polecenia. Nazwę pliku i jego SHA-256
       wiąże z funkcją manifest pakietu przygotowanego dla urządzenia. */
    char sha[65], bl[160];
    memset(pp, 0, sizeof *pp);
    for (size_t i = 0; i < p->n; i++)
        if (strcmp(p->wpisy[i].funkcja, funkcja) == 0) pp->wpis = &p->wpisy[i];
    if (!pp->wpis) {
        snprintf(prz, dlp, "brak_funkcji: %s nie ma w manifeście", funkcja);
        return -1;
    }
    const pakiet_wpis *e = pp->wpis;
    if (czytaj(e->sciezka, &pp->dane, &pp->dl)) {
        snprintf(prz, dlp, "brak_pliku: %s", e->sciezka);
        return -1;
    }
    if ((long long)pp->dl != e->rozmiar) {
        snprintf(prz, dlp, "rozmiar_niezgodny: %zu B, manifest %lld B", pp->dl, e->rozmiar);
        goto zle;
    }
    if (kr_sha256_hex(pp->dane, pp->dl, sha) || strcmp(sha, e->sha256) != 0) {
        snprintf(prz, dlp, "suma_niezgodna: %s, manifest %s", sha, e->sha256);
        goto zle;
    }
    if (wav_parsuj(pp->dane, pp->dl, &pp->wav, bl, sizeof bl)) {
        snprintf(prz, dlp, "plik_nie_dekoduje_sie: %s", bl);
        goto zle;
    }
    if (strcmp(pp->wav.format, e->format) || pp->wav.fs != e->fs || pp->wav.kanaly != e->kanaly) {
        snprintf(prz, dlp, "parametry_niezgodne: plik %s/%d Hz/%d kan., manifest %s/%d Hz/%d kan.", pp->wav.format,
                 pp->wav.fs, pp->wav.kanaly, e->format, e->fs, e->kanaly);
        goto zle;
    }
    long long czas_ms = (long long)(pp->wav.ramek * 1000 / (size_t)pp->wav.fs);
    if (llabs(czas_ms - e->czas_ms) > 1) {
        snprintf(prz, dlp, "czas_niezgodny: plik %lld ms, manifest %lld ms", czas_ms, e->czas_ms);
        goto zle;
    }
    if (wymagaj_180 && (czas_ms < 171000 || czas_ms > 189000)) {
        snprintf(prz, dlp, "czas_niezgodny: %lld ms poza 180 s +/- 5 %%", czas_ms);
        goto zle;
    }
    return 0;
zle:
    pakiet_plik_zwolnij(pp);
    return -1;
}

void pakiet_plik_zwolnij(pakiet_plik *pp) {
    free(pp->dane);
    pp->dane = NULL;
    pp->dl = 0;
}
