/* audio_alsa.c - wyjście LINE OUT przez ALSA (Linux). Kompilacja z -DODB_ALSA i -lasound. */
#include <stdio.h>
#include <stdlib.h>

#include "audio.h"

#ifdef ODB_ALSA
#include <alsa/asoundlib.h>

static int zapisz(audio_t *a, const int16_t *r, size_t n, int cisza, char *blad, size_t dlb) {
    snd_pcm_t *h = a->dane;
    (void)cisza; /* cisza przed startem trafia do urządzenia: wyjście przygotowane, wyciszone (AUDIO-08) */
    while (n > 0) {
        snd_pcm_sframes_t w = snd_pcm_writei(h, r, n);
        if (w < 0) {
            w = snd_pcm_recover(h, (int)w, 1); /* niedopełnienie bufora: wznowienie */
            if (w < 0) {
                snprintf(blad, dlb, "ALSA: %s", snd_strerror((int)w));
                return -1;
            }
            continue;
        }
        r += (size_t)w * (size_t)a->kanaly;
        n -= (size_t)w;
    }
    return 0;
}

static int oproznij(audio_t *a, char *blad, size_t dlb) {
    int e = snd_pcm_drain(a->dane);
    if (e < 0) {
        snprintf(blad, dlb, "ALSA drain: %s", snd_strerror(e));
        return -1;
    }
    return 0;
}

static void zamknij(audio_t *a) {
    snd_pcm_close(a->dane);
    free(a);
}

audio_t *audio_otworz_alsa(const char *urzadzenie, int fs, int kanaly, int bufor_ms, char *blad, size_t dlb) {
    snd_pcm_t *h = NULL;
    int e = snd_pcm_open(&h, urzadzenie, SND_PCM_STREAM_PLAYBACK, 0);
    if (e < 0) {
        snprintf(blad, dlb, "ALSA %s: %s", urzadzenie, snd_strerror(e));
        return NULL;
    }
    /* soft_resample=1: ALSA (plug) dopasuje częstotliwość, gdy karta nie obsługuje fs pliku */
    e = snd_pcm_set_params(h, SND_PCM_FORMAT_S16, SND_PCM_ACCESS_RW_INTERLEAVED, (unsigned)kanaly, (unsigned)fs, 1,
                           (unsigned)bufor_ms * 1000u);
    if (e < 0) {
        snprintf(blad, dlb, "ALSA %s: parametry %d Hz/%d kan.: %s", urzadzenie, fs, kanaly, snd_strerror(e));
        snd_pcm_close(h);
        return NULL;
    }
    audio_t *a = calloc(1, sizeof *a);
    if (!a) {
        snd_pcm_close(h);
        return NULL;
    }
    a->dane = h;
    a->fs = fs;
    a->kanaly = kanaly;
    a->zapisz = zapisz;
    a->oproznij = oproznij;
    a->zamknij = zamknij;
    return a;
}

#else

audio_t *audio_otworz_alsa(const char *urzadzenie, int fs, int kanaly, int bufor_ms, char *blad, size_t dlb) {
    (void)urzadzenie;
    (void)fs;
    (void)kanaly;
    (void)bufor_ms;
    snprintf(blad, dlb, "program zbudowano bez ALSA (make ALSA=1 na Linuksie)");
    return NULL;
}

#endif
