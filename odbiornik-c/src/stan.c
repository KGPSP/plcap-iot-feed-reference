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
    while ((n = fread(kawalek, 1, sizeof kawalek, f)) > 0) j_bufor_dopisz(&b, kawalek, n);
    fclose(f);
    j_wartosc *s = b.dane ? j_parsuj(b.dane, b.dl, bl, sizeof bl) : NULL;
    j_bufor_zwolnij(&b);
    long long wersja = 0;
    if (!s || s->typ != J_OBIEKT || !j_calkowita(j_pole(s, "wersja_stanu"), &wersja) || wersja != 1 ||
        !j_calkowita(j_pole(s, "ostatnia_sekwencja"), &seq) || seq < 0) {
        snprintf(blad, dlb, "plik stanu %s nieczytelny - odtworzenie wymaga decyzji obsługi", sciezka);
        j_zwolnij(s);
        return NULL;
    }
    for (size_t i = 0; i < 3; i++) {
        const j_wartosc *sek = j_pole(s, SEKCJE[i]);
        if (!sek) j_ustaw(s, SEKCJE[i], j_nowy(J_OBIEKT));
        else if (sek->typ != J_OBIEKT) {
            snprintf(blad, dlb, "plik stanu %s: uszkodzona sekcja %s", sciezka, SEKCJE[i]);
            j_zwolnij(s);
            return NULL;
        }
    }
    return s;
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
        if (fd >= 0) {
            fsync(fd);
            close(fd);
        }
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

void stan_przytnij(j_wartosc *s, int64_t teraz_us) {
    for (size_t i = 0; i < 3; i++) {
        j_wartosc *sek = j_pole_m(s, SEKCJE[i]);
        size_t k = 0;
        while (sek && k < sek->n_par) {
            int64_t do_;
            const char *t = j_tekst(j_pole(sek->pary[k].w, "zachowaj_do"));
            /* rekord bez czytelnej daty zostaje - lepiej dłużej niż krócej */
            if (t && czas_iso_parsuj(t, &do_) == 0 && do_ < teraz_us) {
                char *klucz = strdup(sek->pary[k].klucz);
                if (!klucz) return;
                j_usun(sek, klucz);
                free(klucz);
            } else {
                k++;
            }
        }
    }
}
