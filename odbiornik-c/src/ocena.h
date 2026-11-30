/* ocena.h - weryfikacja feedu i kwalifikacja komend; czysta funkcja, bez sieci i sterowania. */
#ifndef ODB_OCENA_H
#define ODB_OCENA_H

#include <stddef.h>
#include <stdint.h>

#include "json.h"
#include "konfiguracja.h"

#define PROFIL_IOT "PL-CAP-DIST-IOT"
#define RETENCJA_US (24LL * 3600 * 1000000)

typedef struct {
    const void **el;
    size_t n, poj;
    int blad;
} lista_t;

typedef struct {
    int przyjety;
    char powod[192];
    lista_t do_uruchomienia;         /* const j_wartosc* */
    lista_t oczekujace;              /* const j_wartosc* */
    lista_t anulowane;               /* const char* (id) */
    lista_t przetworzone_anulowania; /* const char* */
    lista_t po_oknie;                /* const char* */
    lista_t pominiete_id;            /* const char* */
    lista_t pominiete_powod;         /* char* (własne kopie) */
    int64_t zachowaj_do_us;
    int ostrzezenie_pojemnosci;
} ocena_t;

int ocen_feed(const j_wartosc *feed, const j_wartosc *stan, const konf_t *konf, int64_t teraz_us, ocena_t *o);
int ocena_lokalna(const j_wartosc *komenda, const konf_t *konf);
int64_t ocena_retencja(const j_wartosc *komenda, const konf_t *konf, int64_t domyslna);
void ocena_zwolnij(ocena_t *o);
int lista_dodaj(lista_t *l, const void *e);
/* Funkcja alarmowa dla pary typu i kodu (FUN-04); NULL = nieznana. */
const char *ocena_funkcja(const char *command_type, const char *signal_code);

#endif
