/* stan.c */
#include "stan.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "czas.h"

static const char *const SEKCJE[] = {"komendy", "oczekujace", "obserwacje"};

j_wartosc *stan_nowy(int64_t teraz_us) {
    char czas[32];
    j_wartosc *s = j_nowy(J_OBIEKT);
    czas_iso_formatuj(teraz_us, czas);
    if (!s || j_ustaw(s, "wersja_stanu", j_nowa_liczba(1)) || j_ustaw_tekst(s, "utworzono", czas) ||
        j_ustaw(s, "ostatnia_sekwencja", j_nowa_liczba(0)) || j_ustaw(s, "ostatni_etag", j_nowy(J_NULL)) ||
        j_ustaw(s, "feed_wygasa", j_nowy(J_NULL))) {
        j_zwolnij(s);
        return NULL;
    }
    for (size_t i = 0; i < 3; i++)
        if (j_ustaw(s, SEKCJE[i], j_nowy(J_OBIEKT))) {
            j_zwolnij(s);
            return NULL;
        }
    return s;
}

j_wartosc *stan_wczytaj(const char *sciezka, int *brak, char *blad, size_t dlb) {
    FILE *f = fopen(sciezka, "rb");
    j_bufor b = {0};
    char kawalek[8192], bl[160];
    size_t n;
    long long seq;
    *brak = 0;
    if (!f) {
        *brak = errno == ENOENT;
        snprintf(blad, dlb,
                 *brak ? "brak pliku stanu %s. Pierwszą inicjalizację wykonuje uprawniona obsługa poleceniem "
                         "'inicjalizuj'. Utraty stanu nie traktuje się jak pierwszej instalacji."
                       : "nie można odczytać pliku stanu %s",
                 sciezka);
        return NULL;
    }
    int blad_odczytu = 0;
    while ((n = fread(kawalek, 1, sizeof kawalek, f)) > 0) {
        if (j_bufor_dopisz(&b, kawalek, n)) { blad_odczytu = 1; break; }
    }
    blad_odczytu |= ferror(f);
    fclose(f);
    j_wartosc *s = !blad_odczytu && b.dane ? j_parsuj_z_limitem(b.dane, b.dl, bl, sizeof bl, STAN_MAKS_ID) : NULL;
    j_bufor_zwolnij(&b);
    long long wersja = 0;
    if (!s || s->typ != J_OBIEKT || !j_calkowita(j_pole(s, "wersja_stanu"), &wersja) || (wersja != 1 && wersja != 2) ||
        !j_calkowita(j_pole(s, "ostatnia_sekwencja"), &seq) || seq < 0) {
        snprintf(blad, dlb, "plik stanu %s nieczytelny - odtworzenie wymaga decyzji obsługi", sciezka);
        j_zwolnij(s);
        return NULL;
    }
    for (size_t i = 0; i < 3; i++) {
        const j_wartosc *sek = j_pole(s, SEKCJE[i]);
        if (!sek || sek->typ != J_OBIEKT) {
            snprintf(blad, dlb, "plik stanu %s: uszkodzona sekcja %s", sciezka, SEKCJE[i]);
            j_zwolnij(s);
            return NULL;
        }
        for (size_t j = 0; j < sek->n_par; j++) {
            const j_para *p = &sek->pary[j];
            if (!p->dl || strlen(p->klucz) != p->dl || p->w->typ != J_OBIEKT) goto uszkodzony;
        }
    }
    if (wersja == 2) {
        const char *klucz = stan_tekst(s, "strumien");
        const j_wartosc *t = j_pole(s, "tombstones");
        if (!klucz || !t || t->typ != J_TABLICA) goto uszkodzony;
        for (size_t i = 0; i < t->n_el; i++) {
            const char *id = j_tekst(t->el[i]);
            if (!id || !id[0]) goto uszkodzony;
        }
        if (strstr(klucz, "|0.2|2026.2") && stan_pojemnosc(s, NULL, 0, NULL)) goto uszkodzony;
    } else if (j_pole(s, "strumien") || j_pole(s, "tombstones") || j_pole(s, "serwer")) {
        goto uszkodzony;
    }
    return s;
uszkodzony:
    snprintf(blad, dlb, "plik stanu %s: uszkodzona tożsamość lub historia strumienia", sciezka);
    j_zwolnij(s);
    return NULL;
}

int stan_zapisz(const j_wartosc *s, const char *sciezka, char *blad, size_t dlb) {
    /* Plik stanu przechowuje ochronę przed powtórzeniem komendy. Katalog docelowy
       musi pozostać dostępny i trwały po restarcie, także gdy stan zapisuje się przez rename. */
    char tymczasowy[1100], katalog[1100];
    j_bufor b = {0};
    int fd;
    snprintf(tymczasowy, sizeof tymczasowy, "%s.tmp", sciezka);
    if (j_kanoniczny(s, &b) || j_bufor_dopisz(&b, "\n", 1)) {
        j_bufor_zwolnij(&b);
        snprintf(blad, dlb, "brak pamięci przy zapisie stanu");
        return -1;
    }
    fd = open(tymczasowy, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || write(fd, b.dane, b.dl) != (ssize_t)b.dl || fsync(fd) != 0) {
        snprintf(blad, dlb, "zapis stanu %s nieudany: %s", tymczasowy, strerror(errno));
        if (fd >= 0) close(fd);
        j_bufor_zwolnij(&b);
        return -1;
    }
    close(fd);
    j_bufor_zwolnij(&b);
    if (rename(tymczasowy, sciezka) != 0) {
        snprintf(blad, dlb, "zapis stanu %s nieudany: %s", sciezka, strerror(errno));
        return -1;
    }
    snprintf(katalog, sizeof katalog, "%s", sciezka);
    char *u = strrchr(katalog, '/');
    if (u) {
        *u = '\0';
        fd = open(katalog[0] ? katalog : "/", O_RDONLY);
        if (fd < 0 || fsync(fd) != 0) {
            snprintf(blad, dlb, "nieutrwalony katalog stanu %s: %s", katalog, strerror(errno));
            if (fd >= 0) close(fd);
            return -1;
        }
        close(fd);
    }
    return 0;
}

long long stan_sekwencja(const j_wartosc *s) {
    long long v = 0;
    j_calkowita(j_pole(s, "ostatnia_sekwencja"), &v);
    return v;
}

const char *stan_tekst(const j_wartosc *s, const char *pole) {
    return j_tekst(j_pole(s, pole));
}

j_wartosc *stan_sekcja(j_wartosc *s, const char *nazwa) {
    return j_pole_m(s, nazwa);
}

const j_wartosc *stan_rekord(const j_wartosc *s, const char *sekcja, const char *id) {
    return id ? j_pole(j_pole(s, sekcja), id) : NULL;
}

const char *stan_decyzja(const j_wartosc *s, const char *id) {
    return j_tekst(j_pole(stan_rekord(s, "komendy", id), "decyzja"));
}

j_wartosc *stan_nowy_rekord(const char *decyzja, int64_t czas_us, int64_t zachowaj_us) {
    char c1[32], c2[32];
    j_wartosc *r = j_nowy(J_OBIEKT);
    czas_iso_formatuj(czas_us, c1);
    czas_iso_formatuj(zachowaj_us, c2);
    if (!r || j_ustaw_tekst(r, "decyzja", decyzja) || j_ustaw_tekst(r, "czas", c1) ||
        j_ustaw_tekst(r, "zachowaj_do", c2)) {
        j_zwolnij(r);
        return NULL;
    }
    return r;
}

int stan_przypnij(j_wartosc *s, const konf_t *k, int nowy, char *blad, size_t dl) {
    char klucz[112];
    konf_strumien(k, klucz, sizeof klucz);
    const char *obecny = stan_tekst(s, "strumien");
    if ((obecny && strcmp(obecny, klucz)) || (!obecny && !nowy && konf_v02(k))) {
        snprintf(blad, dl, "inny strumień: dla %s zainicjalizuj osobny plik stanu", klucz);
        return -1;
    }
    const char *serwer = stan_tekst(s, "serwer");
    if (j_pole(s, "serwer") && (!serwer || strcmp(serwer, k->serwer))) {
        snprintf(blad, dl, "plik stanu należy do innego serwera; zainicjalizuj osobny plik");
        return -1;
    }
    if (!s || (!serwer && j_ustaw_tekst(s, "serwer", k->serwer)) ||
        (!obecny && (j_ustaw_tekst(s, "strumien", klucz) || j_ustaw(s, "tombstones", j_nowy(J_TABLICA)) ||
                      j_ustaw(s, "wersja_stanu", j_nowa_liczba(2))))) {
        snprintf(blad, dl, "nie można przypisać tożsamości strumienia");
        return -1;
    }
    return 0;
}

int stan_obsluzone(const j_wartosc *s, const char *id) {
    if (!id) return 0;
    if (stan_rekord(s, "komendy", id)) return 1;
    const j_wartosc *t = j_pole(s, "tombstones");
    for (size_t i = 0; t && i < t->n_el; i++) {
        const char *zapisane = j_tekst(t->el[i]);
        if (zapisane && strcmp(id, zapisane) == 0) return 1;
    }
    return 0;
}

static int porownaj_id(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int stan_pojemnosc(const j_wartosc *s, const char *const *nowe, size_t n, int *ostrzezenie) {
    const j_wartosc *k = j_pole(s, "komendy"), *t = j_pole(s, "tombstones");
    size_t nk = k ? k->n_par : 0, nt = t ? t->n_el : 0, liczba = 0, bajty = 2;
    if (ostrzezenie) *ostrzezenie = 0;
    if (nk + nt + n == 0) return 0;
    const char **ids = calloc(nk + nt + n, sizeof *ids);
    if (!ids) return -1;
    for (size_t i = 0; i < nk; i++) ids[i] = k->pary[i].klucz;
    for (size_t i = 0; i < nt; i++) {
        ids[nk + i] = j_tekst(t->el[i]);
        if (!ids[nk + i]) { free(ids); return -1; }
    }
    for (size_t i = 0; i < n; i++) ids[nk + nt + i] = nowe[i];
    qsort(ids, nk + nt + n, sizeof *ids, porownaj_id);
    j_bufor kod = {0};
    int wynik = 0;
    for (size_t i = 0; i < nk + nt + n; i++) {
        if (i && strcmp(ids[i], ids[i - 1]) == 0) continue;
        j_wartosc tekst = {.typ = J_TEKST, .tekst = (char *)ids[i], .dl = strlen(ids[i])};
        kod.dl = 0;
        if (j_kanoniczny(&tekst, &kod)) { wynik = -1; break; }
        bajty += kod.dl + (liczba != 0);
        if (++liczba > STAN_MAKS_ID || bajty > STAN_MAKS_BAJTOW_ID) { wynik = -1; break; }
    }
    if (ostrzezenie) *ostrzezenie = liczba * 5 >= STAN_MAKS_ID * 4 || bajty * 5 >= STAN_MAKS_BAJTOW_ID * 4;
    j_bufor_zwolnij(&kod);
    free(ids);
    return wynik;
}

void stan_przytnij(j_wartosc *s, int64_t teraz_us) {
    const char *klucz = stan_tekst(s, "strumien");
    int v02 = klucz && strstr(klucz, "|0.2|2026.2");
    for (size_t i = 0; i < 3; i++) {
        j_wartosc *sek = j_pole_m(s, SEKCJE[i]);
        if (!sek) continue;
        size_t zachowane = 0;
        for (size_t k = 0; k < sek->n_par; k++) {
            j_para p = sek->pary[k];
            int64_t do_kiedy;
            const char *termin = j_tekst(j_pole(p.w, "zachowaj_do"));
            if (termin && czas_iso_parsuj(termin, &do_kiedy) == 0 &&
                (v02 ? do_kiedy <= teraz_us : do_kiedy < teraz_us)) {
                /* Przy braku pamięci zachowujemy pełny rekord, aby nie utracić ID. */
                if (!v02 || i != 0 || j_dodaj(j_pole_m(s, "tombstones"), j_nowy_tekst(p.klucz)) == 0) {
                    free(p.klucz);
                    j_zwolnij(p.w);
                    continue;
                }
            }
            sek->pary[zachowane++] = p;
        }
        sek->n_par = zachowane;
    }
}
