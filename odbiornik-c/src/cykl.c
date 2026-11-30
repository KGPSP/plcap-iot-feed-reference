/* cykl.c - nadzorca cyklu i odtwarzacz (POSIX). Opis w cykl.h. */
#include "cykl.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "audio.h"
#include "czas.h"
#include "dziennik.h"
#include "json.h"
#include "pakiet.h"
#include "proces.h"

#define GOTOWOSC_ODTWARZACZA_MS 5000
#define POTWIERDZENIE_STARTU_MS 2000

static volatile sig_atomic_t przerwij_cykl = 0;
static void na_sygnal(int s) {
    (void)s;
    przerwij_cykl = 1;
}

/* ---- odtwarzacz (proces potomny nadzorcy) ---------------------------------- */

static void odtwarzacz(const k_audio_t *k, const int16_t *ramki, size_t n, int fs, int we, int wy) {
    char blad[256];
    signal(SIGPIPE, SIG_IGN); /* po awarii nadzorcy dograć sygnał do końca, nie ginąć na zapisie do potoku */
    signal(SIGTERM, SIG_DFL);
    audio_t *a = audio_otworz(k, fs, k->kanaly_wyjscia, blad, sizeof blad);
    if (!a) {
        dprintf(wy, "BLAD %s\n", blad);
        _exit(1);
    }
    size_t porcja = (size_t)fs / 50, blok = (size_t)fs / 10;
    int16_t *cisza = calloc(porcja * (size_t)k->kanaly_wyjscia, sizeof *cisza);
    if (!cisza) _exit(1);
    dprintf(wy, "GOTOWY\n");
    for (;;) { /* wyjście otwarte i wyciszone do polecenia startu (AUDIO-08) */
        struct pollfd p = {we, POLLIN, 0};
        if (poll(&p, 1, 0) > 0) {
            char c = 0;
            if (read(we, &c, 1) <= 0 || c == 'Q') {
                a->zamknij(a);
                _exit(2);
            }
            if (c == 'S') break;
        }
        if (a->zapisz(a, cisza, porcja, 1, blad, sizeof blad)) {
            dprintf(wy, "BLAD %s\n", blad);
            _exit(1);
        }
    }
    dprintf(wy, "START %lld\n", (long long)czas_monotoniczny_us());
    for (size_t i = 0; i < n; i += blok) {
        size_t m = n - i < blok ? n - i : blok;
        if (a->zapisz(a, ramki + i * (size_t)k->kanaly_wyjscia, m, 0, blad, sizeof blad)) {
            dprintf(wy, "BLAD %s\n", blad);
            _exit(1);
        }
        struct pollfd p = {we, POLLIN, 0};
        if (poll(&p, 1, 0) > 0) {
            char c = 0;
            if (read(we, &c, 1) == 1 && c == 'Q') {
                dprintf(wy, "PRZERWANO %lld %zu\n", (long long)czas_monotoniczny_us(), i + m);
                a->zamknij(a);
                _exit(3);
            }
        }
    }
    if (a->oproznij(a, blad, sizeof blad)) {
        dprintf(wy, "BLAD %s\n", blad);
        _exit(1);
    }
    dprintf(wy, "KONIEC %lld %zu\n", (long long)czas_monotoniczny_us(), n);
    a->zamknij(a);
    _exit(0);
}

/* ---- nadzorca ------------------------------------------------------------------ */

typedef struct {
    int fd;
    char buf[512];
    size_t n;
} czytnik_t;

/* 1 = linia, 0 = upłynął termin, -1 = koniec potoku/błąd, -2 = przerwanie (SIGTERM). */
static int czytaj_linie(czytnik_t *c, int64_t termin_mono, char *linia, size_t dl) {
    for (;;) {
        char *nl = memchr(c->buf, '\n', c->n);
        if (nl) {
            size_t k = (size_t)(nl - c->buf), kopia = k < dl - 1 ? k : dl - 1;
            memcpy(linia, c->buf, kopia);
            linia[kopia] = '\0';
            memmove(c->buf, nl + 1, c->n - k - 1);
            c->n -= k + 1;
            return 1;
        }
        if (przerwij_cykl) return -2;
        int64_t teraz = czas_monotoniczny_us();
        if (teraz >= termin_mono) return 0;
        int64_t ms = (termin_mono - teraz) / 1000 + 1;
        struct pollfd p = {c->fd, POLLIN, 0};
        int r = poll(&p, 1, ms > 200 ? 200 : (int)ms);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return -1;
        if (r == 0) continue;
        ssize_t k = read(c->fd, c->buf + c->n, sizeof c->buf - c->n - 1);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0 || c->n + (size_t)k >= sizeof c->buf - 1) return -1;
        c->n += (size_t)k;
    }
}

static void spij_ms(int64_t ms) {
    int64_t koniec = czas_monotoniczny_us() + ms * 1000;
    while (!przerwij_cykl) {
        int64_t zostalo = koniec - czas_monotoniczny_us();
        if (zostalo <= 0) return;
        struct timespec ts = {(time_t)(zostalo / US_NA_S), (long)(zostalo % US_NA_S) * 1000};
        nanosleep(&ts, NULL);
    }
}

static int ptt(const cykl_zlecenie *z, int wlacz, char *blad, size_t dlb) {
    const k_audio_t *a = &z->konf->audio;
    if (z->bez_ptt || strcmp(a->ptt_typ, "polecenie") != 0) return 0;
    return proces_uruchom(wlacz ? a->ptt_wlacz.argv : a->ptt_wylacz.argv, z->komenda, z->funkcja, a->ptt_timeout_s,
                          blad, dlb);
}

static int uzywa_ptt(const cykl_zlecenie *z) {
    return !z->bez_ptt && strcmp(z->konf->audio.ptt_typ, "polecenie") == 0;
}

static int16_t *ramki_wyjscia(const pakiet_plik *pp, const k_audio_t *a, size_t *n) {
    size_t m;
    int16_t *mono = wav_do_s16_mono(&pp->wav, pow(10.0, a->poziom_db / 20.0), &m);
    int k = a->kanaly_wyjscia;
    if (!mono) return NULL;
    int16_t *wy = calloc(m * (size_t)k, sizeof *wy);
    if (!wy) {
        free(mono);
        return NULL;
    }
    int lewy = strcmp(a->kanal, "prawy") != 0, prawy = strcmp(a->kanal, "lewy") != 0;
    for (size_t i = 0; i < m; i++) {
        if (k == 1) {
            wy[i] = mono[i];
        } else {
            wy[2 * i] = lewy ? mono[i] : 0;
            wy[2 * i + 1] = prawy ? mono[i] : 0;
        }
    }
    free(mono);
    *n = m;
    return wy;
}

static void ustaw(cykl_wynik *w, const char *wynik, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
static void ustaw(cykl_wynik *w, const char *wynik, const char *fmt, ...) {
    va_list ap;
    snprintf(w->wynik, sizeof w->wynik, "%s", wynik);
    va_start(ap, fmt);
    vsnprintf(w->przyczyna, sizeof w->przyczyna, fmt, ap);
    va_end(ap);
}

static int otworz_blokade(const char *katalog) {
    char sciezka[K_SCIEZKA + 16];
    snprintf(sciezka, sizeof sciezka, "%s/tor.lock", katalog);
    return open(sciezka, O_RDWR | O_CREAT, 0600);
}

int cykl_tor_zajety(const char *katalog) {
    int fd = otworz_blokade(katalog);
    if (fd < 0) return 1;
    int zajety = flock(fd, LOCK_EX | LOCK_NB) != 0;
    close(fd); /* zamknięcie zwalnia blokadę, jeśli ją uzyskaliśmy */
    return zajety;
}

#define MARKER_PTT "ptt-niepotwierdzone"

int cykl_ptt_niepotwierdzone(const char *katalog) {
    char sciezka[K_SCIEZKA + sizeof MARKER_PTT + 1];
    struct stat st;
    snprintf(sciezka, sizeof sciezka, "%s/%s", katalog, MARKER_PTT);
    return lstat(sciezka, &st) == 0 || errno != ENOENT;
}

/* Wywoływane pod tor.lock. Utrwal katalog przed ON, także na wypadek zaniku zasilania. */
static int marker_ptt(const char *katalog, int ustawic, char *blad, size_t dl) {
    int dir = open(katalog, O_DIRECTORY | O_RDONLY);
    int wynik = dir < 0 ? -1 : 0;
    if (!wynik && ustawic) {
        int f = openat(dir, MARKER_PTT, O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
        if (f < 0) wynik = -1;
        else {
            wynik = fsync(f);
            if (close(f)) wynik = -1;
        }
    } else if (!wynik && unlinkat(dir, MARKER_PTT, 0) && errno != ENOENT) wynik = -1;
    if (!wynik) wynik = fsync(dir);
    if (wynik) snprintf(blad, dl, "marker PTT: %s", strerror(errno));
    if (dir >= 0) close(dir);
    return wynik;
}

int cykl_potwierdz_off(const konf_t *k, char *blad, size_t dl) {
    if (strcmp(k->audio.ptt_typ, "polecenie") != 0 || !k->audio.ptt_wylacz.argv[0]) {
        snprintf(blad, dl, "brak skonfigurowanego adaptera potwierdzającego OFF");
        return -1;
    }
    int fd = otworz_blokade(k->katalog_roboczy);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB)) {
        int zajety = fd >= 0 && errno == EWOULDBLOCK;
        snprintf(blad, dl, "blokada toru: %s", strerror(errno));
        if (fd >= 0) close(fd);
        return zajety ? 1 : -1;
    }
    int wynik = marker_ptt(k->katalog_roboczy, 1, blad, dl);
    /* Także przy awarii zapisu markera próbujemy osiągnąć bezpieczny stan fizyczny. */
    if (proces_uruchom(k->audio.ptt_wylacz.argv, "-", "", k->audio.ptt_timeout_s, blad, dl)) wynik = -1;
    else if (!wynik) wynik = marker_ptt(k->katalog_roboczy, 0, blad, dl);
    close(fd);
    return wynik;
}

static int w_oknie(const cykl_zlecenie *z) {
    int64_t teraz = czas_systemowy_us();
    return (!z->nie_wczesniej_us || teraz >= z->nie_wczesniej_us) &&
           (!z->nie_pozniej_us || teraz <= z->nie_pozniej_us);
}

static void czas_txt(int64_t us, char wyj[32]) {
    if (us) czas_iso_formatuj(us, wyj);
    else strcpy(wyj, "-");
}

static int wykonaj_z_blokada(const cykl_zlecenie *z, cykl_wynik *w, int blokada) {
    const k_audio_t *a = &z->konf->audio;
    pakiet_t pakiet;
    pakiet_plik pp = {0};
    int16_t *ramki = NULL;
    size_t n = 0;
    int do_odtw[2] = {-1, -1}, od_odtw[2] = {-1, -1}, ptt_wl = 0;
    int64_t limit_ptt = 0;
    pid_t odtw = -1;
    char blad[256], linia[256];
    czytnik_t cz = {0};
    struct sigaction sa, stary_term, stary_int, stary_pipe;
    memset(w, 0, sizeof *w);
    ustaw(w, "blad_przed_startem", "nieznany");
    przerwij_cykl = 0;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = na_sygnal;
    sigaction(SIGTERM, &sa, &stary_term);
    sigaction(SIGINT, &sa, &stary_int);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, &stary_pipe);

    /* 1. Jeden cykl na tor (FUN-07: aktywny tor blokuje nowe starty). */
    if (blokada < 0) {
        ustaw(w, "tor_zajety", "inny cykl jest aktywny albo brak dostępu do blokady toru");
        goto koniec;
    }
    if (ftruncate(blokada, 0) == 0) dprintf(blokada, "%ld %s\n", (long)getpid(), z->komenda);

    if (cykl_ptt_niepotwierdzone(z->konf->katalog_roboczy)) {
        ustaw(w, "blad_zwolnienia_ptt", "poprzedni stan PTT wymaga potwierdzenia OFF");
        goto koniec;
    }

    /* 2. Zasób audio sprawdzony przed użyciem (AUDIO-04), bez zastępowania (AUDIO-05). */
    if (pakiet_wczytaj(a->pakiet, &pakiet, blad, sizeof blad)) {
        ustaw(w, "blad_przed_startem", "brak_pakietu: %s", blad);
        goto koniec;
    }
    snprintf(w->wersja_pakietu, sizeof w->wersja_pakietu, "%s", pakiet.wersja);
    if (pakiet_sprawdz(&pakiet, z->funkcja, z->wymagaj_180, &pp, blad, sizeof blad)) {
        ustaw(w, "blad_przed_startem", "%s", blad);
        goto koniec;
    }
    snprintf(w->plik, sizeof w->plik, "%s", pp.wpis->nazwa);
    snprintf(w->sha256, sizeof w->sha256, "%s", pp.wpis->sha256);
    if (!(ramki = ramki_wyjscia(&pp, a, &n))) {
        ustaw(w, "blad_przed_startem", "plik_nie_dekoduje_sie: wartości spoza zakresu");
        goto koniec;
    }
    w->ramek_pliku = n;
    int64_t czas_us = (int64_t)n * US_NA_S / pp.wav.fs, tol_us = (int64_t)a->tolerancja_ms * 1000;

    /* 3. Odtwarzacz: wyjście otwarte, wyciszone, gotowe. */
    if (pipe(do_odtw) || pipe(od_odtw)) {
        ustaw(w, "blad_przed_startem", "blad_odtwarzacza: pipe: %s", strerror(errno));
        goto koniec;
    }
    odtw = fork();
    if (odtw < 0) {
        ustaw(w, "blad_przed_startem", "blad_odtwarzacza: fork: %s", strerror(errno));
        goto koniec;
    }
    if (odtw == 0) {
        int zostaw[2] = {do_odtw[0], od_odtw[1]};
        proces_zamknij_deskryptory(zostaw, 2);
        odtwarzacz(a, ramki, n, pp.wav.fs, do_odtw[0], od_odtw[1]);
    }
    close(do_odtw[0]);
    close(od_odtw[1]);
    do_odtw[0] = od_odtw[1] = -1;
    cz.fd = od_odtw[0];
    int r = czytaj_linie(&cz, czas_monotoniczny_us() + GOTOWOSC_ODTWARZACZA_MS * 1000LL, linia, sizeof linia);
    if (r != 1 || strcmp(linia, "GOTOWY") != 0) {
        ustaw(w, "blad_przed_startem", "blad_odtwarzacza: %s", r == 1 ? linia : "brak gotowości");
        goto koniec;
    }

    /* Przed próbą ON utrwalamy stan niepewny, nawet gdy adapter zwróci błąd po załączeniu. */
    if (uzywa_ptt(z)) {
        if (marker_ptt(z->konf->katalog_roboczy, 1, blad, sizeof blad)) {
            ustaw(w, "blad_przed_startem", "%s", blad);
            goto koniec;
        }
        if (!w_oknie(z) || przerwij_cykl) {
            ustaw(w, "wygasla_w_przygotowaniu", "start poza oknem lub przerwany przed PTT");
            if (marker_ptt(z->konf->katalog_roboczy, 0, blad, sizeof blad))
                ustaw(w, "blad_zwolnienia_ptt", "%s", blad);
            goto koniec;
        }
        limit_ptt = czas_monotoniczny_us() + (int64_t)(a->tpre_ms + a->tpost_ms) * 1000 + czas_us + tol_us;
        ptt_wl = 1;
        if (ptt(z, 1, blad, sizeof blad)) {
            ustaw(w, "blad_przed_startem", "blad_ptt: %s", blad);
            goto koniec;
        }
        w->ptt_on_us = czas_systemowy_us();
        dz(D_WARNING, "zdarzenie=PTT_ON komenda=%s", z->komenda);
        r = czytaj_linie(&cz, czas_monotoniczny_us() + a->tpre_ms * 1000LL, linia, sizeof linia);
        if (r != 0) {
            ustaw(w, "blad_przed_startem", "%s", r == -2 ? "przerwano_przed_startem" : "blad_odtwarzacza w Tpre");
            goto koniec;
        }
    }

    /* 5. Ważność komendy musi pozwalać na rzeczywisty start audio (AUDIO-08). */
    if (!w_oknie(z) || przerwij_cykl) {
        ustaw(w, "wygasla_w_przygotowaniu", "komenda wygasła przed AUDIO START");
        goto koniec;
    }

    /* 6. AUDIO START i pełny plik. */
    if (write(do_odtw[1], "S", 1) != 1) {
        ustaw(w, "blad_przed_startem", "blad_odtwarzacza: brak polecenia startu");
        goto koniec;
    }
    r = czytaj_linie(&cz, czas_monotoniczny_us() + POTWIERDZENIE_STARTU_MS * 1000LL, linia, sizeof linia);
    long long start_mono = 0;
    if (r != 1 || sscanf(linia, "START %lld", &start_mono) != 1) {
        ustaw(w, "blad_przed_startem", "blad_odtwarzacza: %s", r == 1 ? linia : "brak potwierdzenia startu");
        goto koniec;
    }
    w->audio_start_us = czas_systemowy_us();
    dz(D_WARNING, "zdarzenie=AUDIO_START komenda=%s funkcja=%s plik=%s", z->komenda, z->funkcja, w->plik);
    ustaw(w, "przerwany", "brak dowodu zakończenia");
    int64_t termin = start_mono + czas_us + tol_us;
    if (uzywa_ptt(z) && limit_ptt - a->tpost_ms * 1000LL < termin) termin = limit_ptt - a->tpost_ms * 1000LL;
    r = czytaj_linie(&cz, termin, linia, sizeof linia);
    long long stop_mono = 0;
    size_t zagrane = 0;
    if (r == 1 && sscanf(linia, "KONIEC %lld %zu", &stop_mono, &zagrane) == 2) {
        w->ramek = zagrane;
        w->czas_audio_ms = (stop_mono - start_mono) / 1000;
        if (zagrane == n) ustaw(w, "wykonany_w_calosci", "-");
        else ustaw(w, "przerwany", "odtworzono %zu z %zu ramek", zagrane, n);
    } else if (r == 0) { /* zawieszony albo zbyt wolny odtwarzacz: twarde zakończenie */
        kill(odtw, SIGKILL);
        w->czas_audio_ms = (czas_monotoniczny_us() - start_mono) / 1000;
        ustaw(w, "przerwany", "limit_audio: brak końca w %lld ms - odtwarzacz zakończony SIGKILL",
              (long long)((termin - start_mono) / 1000));
    } else if (r == -2) {
        if (write(do_odtw[1], "Q", 1) != 1) kill(odtw, SIGKILL);
        ustaw(w, "przerwany", "przerwano_na_polecenie (SIGTERM nadzorcy)");
    } else {
        ustaw(w, "przerwany", "blad_odtwarzacza: %s", linia[0] ? linia : "odtwarzacz zakończył pracę");
    }
    w->audio_stop_us = czas_systemowy_us();
    dz(D_WARNING, "zdarzenie=AUDIO_STOP komenda=%s wynik=%s", z->komenda, w->wynik);

koniec:
    if (odtw > 0) { /* odtwarzacz zawsze zakończony przed zwolnieniem PTT */
        if (do_odtw[1] >= 0 && write(do_odtw[1], "Q", 1) != 1) {
        }
        int64_t t = czas_monotoniczny_us() + 1000000;
        while (waitpid(odtw, NULL, WNOHANG) == 0) {
            if (czas_monotoniczny_us() > t) {
                kill(odtw, SIGKILL);
                waitpid(odtw, NULL, 0);
                break;
            }
            struct timespec ts = {0, 10000000};
            nanosleep(&ts, NULL);
        }
    }
    if (ptt_wl) {
        if (w->audio_start_us) spij_ms(a->tpost_ms); /* Tpost tylko po rzeczywistym audio */
        if (ptt(z, 0, blad, sizeof blad) && ptt(z, 0, blad, sizeof blad)) {
            dz(D_ERROR, "zdarzenie=BLAD_PTT_OFF komenda=%s blad=%s - PTT może pozostać włączony; ogranicznik "
                        "sprzętowy", z->komenda, blad);
            snprintf(w->przyczyna + strlen(w->przyczyna), sizeof w->przyczyna - strlen(w->przyczyna),
                     "; PTT OFF nieudany: %s", blad);
            snprintf(w->wynik, sizeof w->wynik, "blad_zwolnienia_ptt");
        } else {
            w->ptt_off_us = czas_systemowy_us();
            int po_limicie = czas_monotoniczny_us() > limit_ptt;
            if (marker_ptt(z->konf->katalog_roboczy, 0, blad, sizeof blad))
                ustaw(w, "blad_zwolnienia_ptt", "%s", blad);
            else if (po_limicie && strcmp(w->wynik, "wykonany_w_calosci") == 0)
                ustaw(w, "przekroczono_czas_ptt", "adapter potwierdził OFF po terminie");
            dz(D_WARNING, "zdarzenie=PTT_OFF komenda=%s", z->komenda);
        }
    }
    for (int i = 0; i < 2; i++) {
        if (do_odtw[i] >= 0) close(do_odtw[i]);
        if (od_odtw[i] >= 0) close(od_odtw[i]);
    }
    free(ramki);
    pakiet_plik_zwolnij(&pp);
    char t1[32], t2[32], t3[32], t4[32];
    czas_txt(w->ptt_on_us, t1);
    czas_txt(w->audio_start_us, t2);
    czas_txt(w->audio_stop_us, t3);
    czas_txt(w->ptt_off_us, t4);
    dz(strcmp(w->wynik, "wykonany_w_calosci") == 0 ? D_WARNING : D_ERROR,
       "zdarzenie=CYKL_AUDIO komenda=%s funkcja=%s wynik=%s przyczyna=\"%s\" plik=%s sha256=%s pakiet=%s "
       "wyjscie=%s:%s kanal=%s ptt=%s ptt_on=%s audio_start=%s audio_stop=%s ptt_off=%s czas_audio_ms=%lld "
       "ramek=%zu/%zu",
       z->komenda, z->funkcja, w->wynik, w->przyczyna, w->plik[0] ? w->plik : "-", w->sha256[0] ? w->sha256 : "-",
       w->wersja_pakietu[0] ? w->wersja_pakietu : "-", a->backend, a->urzadzenie, a->kanal,
       uzywa_ptt(z) ? "polecenie" : "brak", t1, t2, t3, t4, w->czas_audio_ms, w->ramek, w->ramek_pliku);
    if (blokada >= 0) close(blokada);
    sigaction(SIGTERM, &stary_term, NULL);
    sigaction(SIGINT, &stary_int, NULL);
    sigaction(SIGPIPE, &stary_pipe, NULL);
    return strcmp(w->wynik, "wykonany_w_calosci") == 0 ? 0 : -1;
}

/* Blokada trafia do nadzorcy razem z fork(). Kolejny odbiornik widzi ją od razu. */
static int zarezerwuj_tor(const char *katalog) {
    int fd = otworz_blokade(katalog);
    if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB)) {
        int blad = errno;
        close(fd);
        errno = blad;
        return -1;
    }
    return fd;
}

int cykl_wykonaj(const cykl_zlecenie *z, cykl_wynik *w) {
    return wykonaj_z_blokada(z, w, zarezerwuj_tor(z->konf->katalog_roboczy));
}

/* Rozdziel wyniki dwóch konfiguracji nawet przy tym samym ID i wspólnym tor.lock. */
int cykl_nazwa_wyniku(const konf_t *k, const char *komenda, char *wyj, size_t dl) {
    char strumien[160], sha[65];
    j_bufor b = {0};
    konf_strumien(k, strumien, sizeof strumien);
    int blad = j_bufor_dopisz(&b, k->plik_stanu, strlen(k->plik_stanu) + 1) ||
               j_bufor_dopisz(&b, strumien, strlen(strumien) + 1) ||
               j_bufor_dopisz(&b, komenda, strlen(komenda)) || kr_sha256_hex(b.dane, b.dl, sha);
    j_bufor_zwolnij(&b);
    return blad || (size_t)snprintf(wyj, dl, "%s/cykle/%s.json", k->katalog_roboczy, sha) >= dl ? -1 : 0;
}

int cykl_zapisz_wynik(const char *katalog, const cykl_zlecenie *z, const cykl_wynik *w) {
    char sciezka[K_SCIEZKA + 160], tymczasowy[K_SCIEZKA + 170], t[32];
    j_wartosc *d = j_nowy(J_OBIEKT);
    j_bufor b = {0};
    int64_t czasy[4] = {w->ptt_on_us, w->audio_start_us, w->audio_stop_us, w->ptt_off_us};
    const char *nazwy[4] = {"ptt_on", "audio_start", "audio_stop", "ptt_off"};
    snprintf(sciezka, sizeof sciezka, "%s/cykle", katalog);
    mkdir(sciezka, 0700);
    if (cykl_nazwa_wyniku(z->konf, z->komenda, sciezka, sizeof sciezka)) {
        j_zwolnij(d);
        return -1;
    }
    snprintf(tymczasowy, sizeof tymczasowy, "%s.tmp", sciezka);
    char strumien[160];
    konf_strumien(z->konf, strumien, sizeof strumien);
    j_ustaw_tekst(d, "strumien", strumien);
    j_ustaw_tekst(d, "plik_stanu", z->konf->plik_stanu);
    j_ustaw_tekst(d, "komenda", z->komenda);
    j_ustaw_tekst(d, "funkcja", z->funkcja);
    j_ustaw_tekst(d, "wynik", w->wynik);
    j_ustaw_tekst(d, "przyczyna", w->przyczyna);
    j_ustaw_tekst(d, "plik", w->plik);
    j_ustaw_tekst(d, "sha256", w->sha256);
    j_ustaw_tekst(d, "pakiet", w->wersja_pakietu);
    j_ustaw(d, "czas_audio_ms", j_nowa_liczba(w->czas_audio_ms));
    j_ustaw(d, "ramek", j_nowa_liczba((long long)w->ramek));
    j_ustaw(d, "ramek_pliku", j_nowa_liczba((long long)w->ramek_pliku));
    for (int i = 0; i < 4; i++) {
        czas_txt(czasy[i], t);
        j_ustaw_tekst(d, nazwy[i], t);
    }
    int ok = d && j_kanoniczny(d, &b) == 0;
    j_zwolnij(d);
    FILE *f = ok ? fopen(tymczasowy, "wb") : NULL;
    ok = f && fwrite(b.dane, 1, b.dl, f) == b.dl && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (f) fclose(f);
    j_bufor_zwolnij(&b);
    return ok && rename(tymczasowy, sciezka) == 0 ? 0 : -1;
}

pid_t cykl_uruchom_w_tle(const cykl_zlecenie *z, char *blad, size_t dlb) {
    int fd = zarezerwuj_tor(z->konf->katalog_roboczy);
    if (fd < 0) {
        int e = errno;
        snprintf(blad, dlb, "rezerwacja toru: %s", strerror(e));
        errno = e;
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        close(fd);
        snprintf(blad, dlb, "fork: %s", strerror(e));
        errno = e;
        return -1;
    }
    if (pid == 0) {
        cykl_wynik w;
        setpgid(0, 0); /* osobna grupa procesów: Ctrl-C odbiornika nie przerywa trwającego sygnału */
        proces_zamknij_deskryptory(&fd, 1);
        wykonaj_z_blokada(z, &w, fd);
        if (cykl_zapisz_wynik(z->konf->katalog_roboczy, z, &w))
            dz(D_ERROR, "zdarzenie=BLAD_ZAPISU_WYNIKU komenda=%s", z->komenda);
        _exit(0);
    }
    close(fd);
    return pid;
}
