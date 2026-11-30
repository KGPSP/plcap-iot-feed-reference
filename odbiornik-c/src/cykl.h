/*
 * cykl.h - cykl wykonawczy sygnału audio z PTT (AUDIO-08, AUDIO-09, FUN-06, FUN-07).
 *
 * Nadzorca cyklu działa w osobnym procesie, niezależnym od odbiornika feedu, i uruchamia
 * odtwarzacz jako kolejny proces:
 *
 *   sprawdzenie pliku -> odtwarzacz otwiera wyjście i podaje ciszę (wyciszone, gotowe)
 *   -> PTT ON -> Tpre -> kontrola ważności komendy -> AUDIO START -> cały plik (180 s)
 *   -> AUDIO STOP -> Tpost -> PTT OFF -> wynik
 *
 * Nadzorca wyznacza termin odtwarzacza zegarem monotonicznym z czasu pliku,
 * tolerancji i budżetu PTT. Programy adaptera PTT mają osobne limity wywołań.
 * Awaria odbiornika pozwala nadzorcy dokończyć rozpoczęty cykl. Ogranicznik
 * sprzętowy zabezpiecza tor w razie awarii samego nadzorcy.
 */
#ifndef ODB_CYKL_H
#define ODB_CYKL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "konfiguracja.h"

typedef struct {
    const konf_t *konf;
    const char *komenda;    /* iotCommandId albo identyfikator polecenia lokalnego */
    const char *funkcja;    /* "ALARM" | "ODWOLANIE" */
    int64_t nie_pozniej_us; /* actionNotAfter (czas systemowy); 0 = bez ograniczenia */
    int bez_ptt;            /* odsłuch lokalny bez emisji zewnętrznej */
    int wymagaj_180;        /* eksploatacja: plik 180 s +/- 5 % */
    int64_t nie_wczesniej_us; /* actionNotBefore, włącznie; 0 dla polecenia lokalnego */
} cykl_zlecenie;

typedef struct {
    char wynik[48]; /* wykonany_w_calosci | przerwany | blad_przed_startem | wygasla_w_przygotowaniu |
                       tor_zajety | blad_zwolnienia_ptt */
    char przyczyna[320];
    int64_t ptt_on_us, audio_start_us, audio_stop_us, ptt_off_us; /* czas systemowy; 0 = nie wystąpiło */
    long long czas_audio_ms;
    size_t ramek, ramek_pliku;
    char plik[256], sha256[65], wersja_pakietu[128];
} cykl_wynik;

/* Cykl w bieżącym procesie (nadzorca). 0 = wykonany w całości. */
int cykl_wykonaj(const cykl_zlecenie *z, cykl_wynik *w);
/* Nadzorca w procesie potomnym; wynik trafia do <katalog_roboczy>/cykle/. Zwraca pid albo -1. */
pid_t cykl_uruchom_w_tle(const cykl_zlecenie *z, char *blad, size_t dl_bledu);
/* 1 = tor zajęty (blokadę trzyma działający nadzorca). */
int cykl_tor_zajety(const char *katalog_roboczy);
/* Marker istnieje od ostatniej próby ON aż do potwierdzenia OFF przez adapter. */
int cykl_ptt_niepotwierdzone(const char *katalog);
int cykl_potwierdz_off(const konf_t *konf, char *blad, size_t dl);
int cykl_zapisz_wynik(const char *katalog_roboczy, const cykl_zlecenie *z, const cykl_wynik *w);
/* Bezpieczna nazwa pliku wyniku dla identyfikatora komendy. */
int cykl_nazwa_wyniku(const konf_t *k, const char *komenda, char *wyj, size_t dl);

#endif
