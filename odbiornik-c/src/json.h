/*
 * json.h - ścisły parser JSON (RFC 8259) i zapis kanoniczny.
 *
 * Zapis kanoniczny odtwarza canonicalizeJson z CAP_ALERT: klucze obiektów
 * posortowane, tablice w kolejności, bez białych znaków, UTF-8 bez \uXXXX
 * (poza znakami sterującymi). Parser przyjmuje wyłącznie liczby całkowite
 * |x| <= 2^53, bo kontrakt PL-CAP-DIST-IOT innych nie zawiera; wszystko inne
 * (ułamki, wykładniki, powtórzone klucze, samotne surogaty, zły UTF-8) jest
 * odrzucane - fail-closed.
 *
 * Rdzeń bez zależności od systemu operacyjnego (przenośny na mikrokontroler).
 */
#ifndef ODB_JSON_H
#define ODB_JSON_H

#include <stddef.h>

#define J_MAKS_CALKOWITA 9007199254740992LL /* 2^53 */

typedef enum { J_NULL, J_FALSZ, J_PRAWDA, J_LICZBA, J_TEKST, J_TABLICA, J_OBIEKT } j_typ;

typedef struct j_wartosc j_wartosc;

typedef struct {
    char *klucz;
    size_t dl;
    j_wartosc *w;
} j_para;

struct j_wartosc {
    j_typ typ;
    long long liczba;  /* J_LICZBA */
    char *tekst;       /* J_TEKST: UTF-8, dodatkowo zakończony \0 */
    size_t dl;         /* J_TEKST: długość w bajtach */
    j_wartosc **el;    /* J_TABLICA */
    size_t n_el;
    j_para *pary;      /* J_OBIEKT */
    size_t n_par;
    size_t poj;
};

typedef struct {
    char *dane;
    size_t dl;
    size_t poj;
} j_bufor;

/* Parsowanie. Zwraca NULL i opis w `blad` przy błędzie. */
j_wartosc *j_parsuj(const char *dane, size_t dl, char *blad, size_t dl_bledu);
/* Osobny budżet liczby kluczy obiektu, np. dla trwałej historii urządzenia. */
j_wartosc *j_parsuj_z_limitem(const char *dane, size_t dl, char *blad, size_t dl_bledu, size_t maks_kluczy);
void j_zwolnij(j_wartosc *w);

/* Odczyt. */
const j_wartosc *j_pole(const j_wartosc *obiekt, const char *klucz);
j_wartosc *j_pole_m(j_wartosc *obiekt, const char *klucz);
const char *j_tekst(const j_wartosc *w); /* NULL: nie tekst albo zawiera \0 */
int j_calkowita(const j_wartosc *w, long long *wynik); /* 1: liczba */

/* Budowa. j_ustaw i j_dodaj przejmują `w` także przy błędzie. */
j_wartosc *j_nowy(j_typ typ);
j_wartosc *j_nowy_tekst(const char *s);
j_wartosc *j_nowa_liczba(long long n);
int j_ustaw(j_wartosc *obiekt, const char *klucz, j_wartosc *w);
int j_ustaw_tekst(j_wartosc *obiekt, const char *klucz, const char *tekst);
int j_usun(j_wartosc *obiekt, const char *klucz);
int j_dodaj(j_wartosc *tablica, j_wartosc *w);
j_wartosc *j_kopia(const j_wartosc *w);

/* Zapis kanoniczny; `pomin` - klucz pomijany wyłącznie na najwyższym poziomie. */
int j_kanoniczny(const j_wartosc *w, j_bufor *b);
int j_kanoniczny_bez(const j_wartosc *obiekt, const char *pomin, j_bufor *b);
int j_bufor_dopisz(j_bufor *b, const void *dane, size_t dl);
void j_bufor_zwolnij(j_bufor *b);

#endif
