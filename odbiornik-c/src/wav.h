/*
 * wav.h - dekoder RIFF/WAVE i analiza struktury sygnału (rdzeń przenośny).
 *
 * Obsługiwane: PCM 8/16/24/32 bit, IEEE float 32/64 bit, WAVE_FORMAT_EXTENSIBLE,
 * 1 albo 2 kanały, 8-96 kHz. Pakiet KG PSP syreny_v20250528 używa float32
 * (alarm ludności - stereo), choć karta referencyjna podaje PCM 16-bit mono,
 * więc dekoder przyjmuje oba warianty. Pliku nie zapętla się ani nie skraca (AUDIO-05).
 */
#ifndef ODB_WAV_H
#define ODB_WAV_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int zmiennoprzecinkowy; /* 0 = PCM całkowity, 1 = IEEE float */
    int kanaly;
    int fs;
    int bity;
    size_t ramek;
    const unsigned char *dane; /* wskazuje do bufora pliku */
    size_t dl_danych;
    char format[16]; /* "pcm16", "float32", ... (jak w manifeście) */
} wav_info;

typedef struct {
    double czas_s;
    double szczyt_dbfs;
    double rms_dbfs;
    double f_min_hz, f_max_hz; /* percentyl 5 i 95 częstotliwości podstawowej w oknach 100 ms */
    double f_mediana_hz;
    double okres_modulacji_s;  /* 0, gdy sygnał ciągły */
    int modulowany;
    double udzial_ciszy;       /* udział okien poniżej -40 dBFS */
    int kanaly_zgodne;         /* 1: kanały różnią się o mniej niż 1e-4 (dla mono zawsze 1) */
} wav_analiza;

int wav_parsuj(const unsigned char *plik, size_t dl, wav_info *w, char *blad, size_t dl_bledu);
/* Próbka [-1, 1] ramki i kanału; NaN/nieskończoność zwraca jako NaN. */
double wav_probka(const wav_info *w, size_t ramka, int kanal);
/* Sygnał mono S16 (średnia kanałów), wzmocnienie <= 1, nasycenie. NULL przy NaN albo braku pamięci. */
int16_t *wav_do_s16_mono(const wav_info *w, double wzmocnienie, size_t *n);
int wav_analizuj(const wav_info *w, wav_analiza *a);

#endif
