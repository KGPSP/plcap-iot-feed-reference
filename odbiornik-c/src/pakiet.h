/*
 * pakiet.h - zatwierdzony pakiet plików WAV z manifestem (AUDIO-01..06).
 *
 * manifest.json:
 * {"wersja":"syreny_v20250528",
 *  "funkcje":{"ALARM":{"plik":"1_alarm_ludnosci.wav","sha256":"...","rozmiar":11533836,
 *                      "format":"float32","fs":8000,"kanaly":2,"czas_ms":180000},
 *             "ODWOLANIE":{...}}}
 * "plik" to sama nazwa w katalogu manifestu - komenda nie wskazuje ścieżki ani URL (AUDIO-03).
 */
#ifndef ODB_PAKIET_H
#define ODB_PAKIET_H

#include <stddef.h>

#include "konfiguracja.h"
#include "wav.h"

#define PAKIET_MAKS_FUNKCJI 4

typedef struct {
    char funkcja[16];
    char nazwa[256];
    char sciezka[K_SCIEZKA];
    char sha256[65];
    long long rozmiar;
    char format[16];
    int fs, kanaly;
    long long czas_ms;
} pakiet_wpis;

typedef struct {
    char wersja[128];
    pakiet_wpis wpisy[PAKIET_MAKS_FUNKCJI];
    size_t n;
} pakiet_t;

typedef struct {
    unsigned char *dane; /* cały plik; wav.dane wskazuje do środka */
    size_t dl;
    wav_info wav;
    const pakiet_wpis *wpis;
} pakiet_plik;

int pakiet_wczytaj(const char *manifest, pakiet_t *p, char *blad, size_t dl_bledu);
/*
 * Sprawdza zasób funkcji: obecność, rozmiar, SHA-256, dekodowanie, zgodność z manifestem i rzeczywisty
 * czas trwania. `wymagaj_180` (eksploatacja): 180 s ± 5 % (wytyczne KG PSP, § 7 ust. 1).
 * Przy błędzie `przyczyna` = brak_funkcji | brak_pliku | rozmiar_niezgodny | suma_niezgodna |
 * plik_nie_dekoduje_sie | parametry_niezgodne | czas_niezgodny (AUDIO-10: odrębne przyczyny).
 */
int pakiet_sprawdz(const pakiet_t *p, const char *funkcja, int wymagaj_180, pakiet_plik *wynik, char *przyczyna,
                   size_t dl_przyczyny);
void pakiet_plik_zwolnij(pakiet_plik *pp);

#endif
