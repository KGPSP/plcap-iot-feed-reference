/* audio_plik.c - wyjście do pliku surowego S16LE, opcjonalnie w tempie odtwarzania. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio.h"

typedef struct {
    FILE *f;
    int tempo;
} plik_t;

static void czekaj_ramki(const audio_t *a, size_t n) {
    /* Tempo testu zależy od odmierzania każdego bloku. Czas zapisu i pracy systemu
       sumuje się między blokami. Wynik próby długiego pliku jest w ../../WERYFIKACJA.md. */
    long long ns = (long long)n * 1000000000LL / a->fs;
    struct timespec ts = {(time_t)(ns / 1000000000LL), (long)(ns % 1000000000LL)};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static int zapisz(audio_t *a, const int16_t *r, size_t n, int cisza, char *blad, size_t dlb) {
    plik_t *p = a->dane;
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
