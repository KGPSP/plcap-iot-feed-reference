/* konfiguracja.h - konfiguracja odbiornika i toru audio/PTT (plik JSON, liczby całkowite). */
#ifndef ODB_KONFIGURACJA_H
#define ODB_KONFIGURACJA_H

#include <stddef.h>
#include <stdint.h>

#include "kryptografia.h"
#include "podpis.h"

#define K_MAKS_WERSJI 8
#define K_MAKS_TERC 32
#define K_MAKS_KLUCZY 8
#define K_MAKS_ARGV 16
#define K_SCIEZKA 1024

typedef struct {
    char kid[128];
    kr_klucz *klucz;
    char odcisk[65];
    int ma_termin;
    int64_t wazny_do_us;
} k_klucz_t;

typedef struct {
    char *argv[K_MAKS_ARGV + 1]; /* zakończone NULL */
} k_argv_t;

typedef struct {
    char pakiet[K_SCIEZKA];  /* manifest.json zatwierdzonego pakietu WAV */
    char backend[16];        /* "alsa" | "plik" */
    char urzadzenie[K_SCIEZKA]; /* ALSA: nazwa PCM (np. "default", "plughw:0,0"); plik: ścieżka */
    int kanaly_wyjscia;      /* 1 albo 2 */
    char kanal[8];           /* "lewy" | "prawy" | "oba" - dla 2 kanałów (AUDIO-07: CH1 = lewy) */
    int poziom_db;           /* -60..0, tylko tłumienie */
    int bufor_ms;            /* ALSA: latencja bufora */
    int tempo_rzeczywiste;   /* plik: 1 = zapis w tempie odtwarzania */
    char ptt_typ[16];        /* "brak" | "polecenie" */
    k_argv_t ptt_wlacz, ptt_wylacz;
    int ptt_timeout_s;
    int tpre_ms, tpost_ms, tolerancja_ms;
} k_audio_t;

typedef struct {
    char serwer[256];
    char srodowisko[64];
    char klasa[64];
    char wersje_profilu[K_MAKS_WERSJI][32];
    size_t n_wp;
    char wersje_slownika[K_MAKS_WERSJI][32];
    size_t n_ws;
    char terc[K_MAKS_TERC][8];
    size_t n_terc;
    k_klucz_t klucze[K_MAKS_KLUCZY];
    size_t n_kluczy;
    char plik_stanu[K_SCIEZKA];
    char katalog_roboczy[K_SCIEZKA]; /* katalog pliku stanu: tor.lock, cykle/ */
    int wykonanie;                   /* 0 = obserwacja */
    int okres_s, timeout_s, max_rozjazd_s;
    char wyjscie_typ[16];            /* "symulacja" | "audio" */
    k_audio_t audio;
    int dopusc_http_lokalny;
} konf_t;

void konf_strumien(const konf_t *k, char *wyj, size_t dl);
int konf_v02(const konf_t *k);
int konf_wczytaj(const char *sciezka, konf_t *k, char *blad, size_t dl_bledu);
void konf_zwolnij(konf_t *k);
/* Klucze ważne w chwili `teraz_us`. */
size_t konf_aktywne_klucze(const konf_t *k, int64_t teraz_us, kr_wpis *wyj, size_t maks);
/* Sprawdza adres serwera (https; http tylko lokalnie przy dopusc) i zapisuje go bez końcowego '/'. */
int konf_sprawdz_serwer(const char *serwer, int dopusc_http_lokalny, char *wyj, size_t dl, char *blad,
                        size_t dl_bledu);
/* Ścieżka względna wobec katalogu `katalog`. */
int konf_sciezka(const char *katalog, const char *sciezka, char *wyj, size_t dl);

#endif
