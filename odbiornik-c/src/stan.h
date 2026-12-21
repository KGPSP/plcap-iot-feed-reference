/*
 * stan.h - trwały stan odbiornika jako dokument JSON, zgodny z wersją Python:
 * {"wersja_stanu":1, "ostatnia_sekwencja":N, "ostatni_etag":..., "feed_wygasa":...,
 *  "komendy":{id:{decyzja,czas,zachowaj_do,...}}, "oczekujace":{...}, "obserwacje":{...}}
 */
#ifndef ODB_STAN_H
#define ODB_STAN_H

#include <stddef.h>
#include <stdint.h>

#include "json.h"
#include "konfiguracja.h"

#define STAN_MAKS_ID 50000u
#define STAN_MAKS_BAJTOW_ID (4u * 1024u * 1024u)

j_wartosc *stan_nowy(int64_t teraz_us);
/* NULL przy błędzie; *brak_pliku = 1, gdy plik nie istnieje. */
j_wartosc *stan_wczytaj(const char *sciezka, int *brak_pliku, char *blad, size_t dl_bledu);
/* Zapis atomowy: plik tymczasowy, fsync, rename, fsync katalogu. 0 = ok. */
int stan_zapisz(const j_wartosc *stan, const char *sciezka, char *blad, size_t dl_bledu);

/* Jeden plik należy do jednego serwera i strumienia (środowisko, profil, słownik). */
int stan_przypnij(j_wartosc *s, const konf_t *k, int nowy, char *blad, size_t dl);
int stan_obsluzone(const j_wartosc *s, const char *id);
/* Wspólny budżet wszystkich zakończonych prób, również po redukcji do samego ID. */
int stan_pojemnosc(const j_wartosc *s, const char *const *nowe_id, size_t n, int *ostrzezenie);
long long stan_sekwencja(const j_wartosc *s);
const char *stan_tekst(const j_wartosc *s, const char *pole);
j_wartosc *stan_sekcja(j_wartosc *s, const char *nazwa); /* komendy | oczekujace | obserwacje */
const j_wartosc *stan_rekord(const j_wartosc *s, const char *sekcja, const char *id);
const char *stan_decyzja(const j_wartosc *s, const char *id); /* z sekcji komendy */
/* Nowy rekord {decyzja, czas, zachowaj_do}. */
j_wartosc *stan_nowy_rekord(const char *decyzja, int64_t czas_us, int64_t zachowaj_do_us);
/* Usuwa rekordy po retencji; nigdy nie zmienia sekwencji. */
void stan_przytnij(j_wartosc *s, int64_t teraz_us);

#endif
