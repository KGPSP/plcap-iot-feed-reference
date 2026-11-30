/* audio_plik.c - wyjście do pliku surowego S16LE, opcjonalnie w tempie odtwarzania. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio.h"
#include "czas.h"

typedef struct {
    FILE *f;
    int tempo;
    int64_t poczatek_us;
    int64_t ramki;
    int cisza;
} plik_t;

/* Jeden zegar dla całego nagrania. Narzut zapisu i planisty nie kumuluje się. */
static void czekaj_ramki(const audio_t *a, size_t n) {
    plik_t *p = a->dane;
    p->ramki += (int64_t)n;
    int64_t termin = p->poczatek_us + p->ramki * US_NA_S / a->fs;
    int64_t pozostalo;
    while ((pozostalo = termin - czas_monotoniczny_us()) > 0) {
        struct timespec t = {(time_t)(pozostalo / US_NA_S), (long)(pozostalo % US_NA_S) * 1000};
        if (nanosleep(&t, NULL) && errno != EINTR) break;
    }
}

static int zapisz(audio_t *a, const int16_t *r, size_t n, int cisza, char *blad, size_t dlb) {
    plik_t *p = a->dane;
    if (!p->poczatek_us || p->cisza != cisza) {
        p->poczatek_us = czas_monotoniczny_us();
        p->ramki = 0;
        p->cisza = cisza;
    }
    if (!cisza) {
        for (size_t i = 0; i < n * (size_t)a->kanaly; i++) { /* jawnie little-endian */
            unsigned char b[2] = {(unsigned char)(r[i] & 0xFF), (unsigned char)(((uint16_t)r[i] >> 8) & 0xFF)};
            if (fwrite(b, 1, 2, p->f) != 2) {
                snprintf(blad, dlb, "zapis audio do pliku: %s", strerror(errno));
                return -1;
            }
        }
    }
    if (p->tempo || cisza) czekaj_ramki(a, n);
    return 0;
}

static int oproznij(audio_t *a, char *blad, size_t dlb) {
    plik_t *p = a->dane;
    if (fflush(p->f) != 0) {
        snprintf(blad, dlb, "zapis audio do pliku: %s", strerror(errno));
        return -1;
    }
    return 0;
}

static void zamknij(audio_t *a) {
    plik_t *p = a->dane;
    fclose(p->f);
    free(p);
    free(a);
}

audio_t *audio_otworz_plik(const char *sciezka, int fs, int kanaly, int tempo, char *blad, size_t dlb) {
    audio_t *a = calloc(1, sizeof *a);
    plik_t *p = calloc(1, sizeof *p);
    if (!a || !p || !(p->f = fopen(sciezka, "wb"))) {
        snprintf(blad, dlb, "nie można otworzyć wyjścia audio %s", sciezka);
        free(a);
        free(p);
        return NULL;
    }
    p->tempo = tempo;
    a->dane = p;
    a->fs = fs;
    a->kanaly = kanaly;
    a->zapisz = zapisz;
    a->oproznij = oproznij;
    a->zamknij = zamknij;
    return a;
}

audio_t *audio_otworz(const k_audio_t *k, int fs, int kanaly, char *blad, size_t dlb) {
    if (strcmp(k->backend, "plik") == 0) return audio_otworz_plik(k->urzadzenie, fs, kanaly, k->tempo_rzeczywiste, blad, dlb);
    return audio_otworz_alsa(k->urzadzenie, fs, kanaly, k->bufor_ms, blad, dlb);
}
