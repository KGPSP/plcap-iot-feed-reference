/* wav.c - dekoder WAV i analiza struktury sygnału. */
#include "wav.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t le16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int wav_parsuj(const unsigned char *plik, size_t dl, wav_info *w, char *blad, size_t dlb) {
    int jest_fmt = 0;
    unsigned tag = 0, kanaly = 0, bity = 0, blok = 0;
    uint32_t fs = 0;
    memset(w, 0, sizeof *w);
    if (dl < 12 || memcmp(plik, "RIFF", 4) != 0 || memcmp(plik + 8, "WAVE", 4) != 0) {
        snprintf(blad, dlb, "to nie jest plik RIFF/WAVE");
        return -1;
    }
    size_t i = 12;
    while (i + 8 <= dl) {
        const unsigned char *id = plik + i;
        size_t n = le32(plik + i + 4);
        if (n > dl - i - 8) {
            snprintf(blad, dlb, "fragment '%.4s' wykracza poza plik", (const char *)id);
            return -1;
        }
        const unsigned char *t = plik + i + 8;
        if (memcmp(id, "fmt ", 4) == 0) {
            if (n < 16) {
                snprintf(blad, dlb, "za krótki fragment fmt");
                return -1;
            }
            tag = le16(t);
            kanaly = le16(t + 2);
            fs = le32(t + 4);
            blok = le16(t + 12);
            bity = le16(t + 14);
            if (tag == 0xFFFE) { /* WAVE_FORMAT_EXTENSIBLE: format w GUID podformatu */
                if (n < 40) {
                    snprintf(blad, dlb, "niepełny WAVE_FORMAT_EXTENSIBLE");
                    return -1;
                }
                tag = le16(t + 24);
            }
            jest_fmt = 1;
        } else if (memcmp(id, "data", 4) == 0) {
            if (!jest_fmt) {
                snprintf(blad, dlb, "fragment data przed fmt");
                return -1;
            }
            w->dane = t;
            w->dl_danych = n;
        }
        i += 8 + n + (n & 1);
    }
    if (!jest_fmt || !w->dane) {
        snprintf(blad, dlb, "brak fragmentu fmt albo data");
        return -1;
    }
    if (!((tag == 1 && (bity == 8 || bity == 16 || bity == 24 || bity == 32)) ||
          (tag == 3 && (bity == 32 || bity == 64)))) {
        snprintf(blad, dlb, "nieobsługiwany format (znacznik %u, %u bit)", tag, bity);
        return -1;
    }
    if (kanaly < 1 || kanaly > 2 || fs < 8000 || fs > 96000 || blok != kanaly * bity / 8) {
        snprintf(blad, dlb, "nieobsługiwane parametry: %u kanały, %u Hz, blok %u", kanaly, (unsigned)fs, blok);
        return -1;
    }
    if (w->dl_danych == 0 || w->dl_danych % blok) {
        snprintf(blad, dlb, "długość danych nie jest wielokrotnością ramki");
        return -1;
    }
    w->zmiennoprzecinkowy = tag == 3;
    w->kanaly = (int)kanaly;
    w->fs = (int)fs;
    w->bity = (int)bity;
    w->ramek = w->dl_danych / blok;
    snprintf(w->format, sizeof w->format, "%s%u", tag == 3 ? "float" : "pcm", bity);
    return 0;
}

double wav_probka(const wav_info *w, size_t ramka, int kanal) {
    size_t bajty = (size_t)w->bity / 8;
    const unsigned char *p = w->dane + (ramka * (size_t)w->kanaly + (size_t)kanal) * bajty;
    if (w->zmiennoprzecinkowy) {
        if (w->bity == 32) {
            uint32_t u = le32(p);
            float f;
            memcpy(&f, &u, sizeof f);
            return isfinite(f) ? (double)f : NAN;
        }
        uint64_t u = (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
        double d;
        memcpy(&d, &u, sizeof d);
        return isfinite(d) ? d : NAN;
    }
    switch (w->bity) {
    case 8: return ((int)p[0] - 128) / 128.0;
    case 16: return (int16_t)le16(p) / 32768.0;
    case 24: {
        int32_t v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8;
        return v / 8388608.0;
    }
    default: return (int32_t)le32(p) / 2147483648.0;
    }
}

static double mono(const wav_info *w, size_t r) {
    double s = 0;
    for (int k = 0; k < w->kanaly; k++) s += wav_probka(w, r, k);
    return s / w->kanaly;
}

int16_t *wav_do_s16_mono(const wav_info *w, double wzmocnienie, size_t *n) {
    int16_t *wynik = malloc((w->ramek ? w->ramek : 1) * sizeof *wynik);
    if (!wynik) return NULL;
    for (size_t r = 0; r < w->ramek; r++) {
        double v = mono(w, r);
        if (isnan(v)) {
            free(wynik);
            return NULL;
        }
        v *= wzmocnienie;
        if (v > 32767.0 / 32768.0) v = 32767.0 / 32768.0;
        if (v < -1.0) v = -1.0;
        wynik[r] = (int16_t)lrint(v * 32768.0);
    }
    *n = w->ramek;
    return wynik;
}

static int porownaj_d(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FFT_N 2048

/* FFT radix-2 w miejscu (re, im), N = 2^k. */
static void fft(double *re, double *im, size_t n) {
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (size_t dl = 2; dl <= n; dl <<= 1) {
        double kat = -2 * M_PI / (double)dl, wr = cos(kat), wi = sin(kat);
        for (size_t i = 0; i < n; i += dl) {
            double cr = 1, ci = 0;
            for (size_t k = 0; k < dl / 2; k++) {
                size_t a = i + k, b = i + k + dl / 2;
                double tr = re[b] * cr - im[b] * ci, ti = re[b] * ci + im[b] * cr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr; im[a] += ti;
                double nr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = nr;
            }
        }
    }
}

/* Częstotliwość podstawowa okna: maksimum widma 150-1500 Hz (okno Hanna, interpolacja paraboliczna). */
static double czestotliwosc(const wav_info *w, size_t od, size_t n, double *re, double *im) {
    for (size_t i = 0; i < FFT_N; i++) {
        re[i] = i < n ? mono(w, od + i) * (0.5 - 0.5 * cos(2 * M_PI * (double)i / (double)(n - 1))) : 0;
        im[i] = 0;
    }
    fft(re, im, FFT_N);
    size_t lo = (size_t)(150.0 * FFT_N / w->fs), hi = (size_t)(1500.0 * FFT_N / w->fs), k = lo;
    double maks = -1;
    if (hi >= FFT_N / 2) hi = FFT_N / 2 - 1;
    for (size_t i = lo; i <= hi; i++) {
        double m = re[i] * re[i] + im[i] * im[i];
        if (m > maks) { maks = m; k = i; }
    }
    double a = sqrt(re[k - 1] * re[k - 1] + im[k - 1] * im[k - 1]), b = sqrt(maks),
           c = sqrt(re[k + 1] * re[k + 1] + im[k + 1] * im[k + 1]), d = a - 2 * b + c;
    double przes = d != 0 ? 0.5 * (a - c) / d : 0;
    return ((double)k + przes) * w->fs / FFT_N;
}

int wav_analizuj(const wav_info *w, wav_analiza *a) {
    size_t okno = (size_t)w->fs / 10, n_okien = w->ramek / (okno ? okno : 1), z_sygnalem = 0, cisza = 0;
    double szczyt = 0, suma2 = 0;
    double *f = calloc(n_okien ? n_okien : 1, sizeof *f), *posort = calloc(n_okien ? n_okien : 1, sizeof *f);
    double *re = malloc(FFT_N * sizeof *re), *im = malloc(FFT_N * sizeof *im);
    int wynik = -1;
    memset(a, 0, sizeof *a);
    if (!f || !posort || !re || !im || okno > FFT_N) goto koniec;
    a->czas_s = (double)w->ramek / w->fs;
    a->kanaly_zgodne = 1;
    for (size_t r = 0; r < w->ramek; r++) {
        double v = mono(w, r);
        if (isnan(v)) goto koniec;
        if (w->kanaly == 2 && fabs(wav_probka(w, r, 0) - wav_probka(w, r, 1)) > 1e-4) a->kanaly_zgodne = 0;
        if (fabs(v) > szczyt) szczyt = fabs(v);
        suma2 += v * v;
    }
    a->szczyt_dbfs = szczyt > 0 ? 20 * log10(szczyt) : -200;
    a->rms_dbfs = suma2 > 0 ? 10 * log10(suma2 / (double)w->ramek) : -200;
    for (size_t o = 0; o < n_okien; o++) { /* okna 100 ms; ciche (< -40 dBFS RMS) pomijane */
        double e = 0;
        for (size_t r = o * okno; r < (o + 1) * okno; r++) e += mono(w, r) * mono(w, r);
        if (10 * log10(e / (double)okno + 1e-30) < -40) {
            f[o] = -1;
            cisza++;
            continue;
        }
        f[o] = czestotliwosc(w, o * okno, okno, re, im);
        posort[z_sygnalem++] = f[o];
    }
    a->udzial_ciszy = n_okien ? (double)cisza / (double)n_okien : 1;
    if (z_sygnalem) {
        qsort(posort, z_sygnalem, sizeof *posort, porownaj_d);
        double p25 = posort[z_sygnalem / 4], p75 = posort[z_sygnalem * 3 / 4];
        a->f_min_hz = posort[z_sygnalem * 5 / 100];
        a->f_max_hz = posort[z_sygnalem * 95 / 100];
        a->f_mediana_hz = posort[z_sygnalem / 2];
        a->modulowany = p75 - p25 > 50; /* ton ciągły: rozstęp międzykwartylowy kilka Hz */
        if (a->modulowany) { /* okres: wejścia powyżej p75 po zejściu poniżej p25 (histereza) */
            double pierwsze = -1, ostatnie = -1;
            int liczba = 0, nisko = 0;
            for (size_t o = 0; o < n_okien; o++) {
                if (f[o] < 0) continue;
                if (f[o] <= p25) nisko = 1;
                else if (f[o] >= p75 && nisko) {
                    double t = (double)o * 0.1;
                    if (pierwsze < 0) pierwsze = t;
                    ostatnie = t;
                    liczba++;
                    nisko = 0;
                }
            }
            if (liczba > 1) a->okres_modulacji_s = (ostatnie - pierwsze) / (liczba - 1);
        }
    }
    wynik = 0;
koniec:
    free(f);
    free(posort);
    free(re);
    free(im);
    return wynik;
}
