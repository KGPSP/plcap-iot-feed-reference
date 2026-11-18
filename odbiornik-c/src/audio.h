/*
 * audio.h - wyjście audio S16 z przeplotem kanałów.
 * Backendy: "alsa" (Linux, LINE OUT; audio_alsa.c) i "plik" (surowe S16LE - testy i odsłuch
 * bez emisji zewnętrznej; audio_plik.c).
 */
#ifndef ODB_AUDIO_H
#define ODB_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#include "konfiguracja.h"

typedef struct audio_s audio_t;
struct audio_s {
    /* Zapis n ramek; `cisza` = 1 dla wypełnienia przed startem (backend plik go nie zapisuje). */
    int (*zapisz)(audio_t *a, const int16_t *ramki, size_t n, int cisza, char *blad, size_t dl_bledu);
    int (*oproznij)(audio_t *a, char *blad, size_t dl_bledu); /* czeka na odtworzenie bufora */
    void (*zamknij)(audio_t *a);
    int fs, kanaly;
    void *dane;
};

audio_t *audio_otworz(const k_audio_t *k, int fs, int kanaly, char *blad, size_t dl_bledu);
audio_t *audio_otworz_plik(const char *sciezka, int fs, int kanaly, int tempo_rzeczywiste, char *blad, size_t dlb);
audio_t *audio_otworz_alsa(const char *urzadzenie, int fs, int kanaly, int bufor_ms, char *blad, size_t dlb);

#endif
