/* odbiornik.h - pętla odbiornika IoT Feed: pobranie, ocena, trwały stan, zlecenie cyklu. */
#ifndef ODB_ODBIORNIK_H
#define ODB_ODBIORNIK_H

#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "http.h"
#include "json.h"
#include "konfiguracja.h"

#define SCIEZKA_FEED "/api/v1/iot/feed"
#define SCIEZKA_PROFIL "/api/v1/iot/profile"
#define SCIEZKA_SLOWNIKI "/api/v1/iot/dictionaries"
#define SCIEZKA_KLUCZ "/api/v1/iot/public-key"

typedef struct odbiornik_s odbiornik_t;
typedef int (*transport_fn)(void *ctx, const char *url, const char *if_none_match, int timeout_s, http_odp_t *odp,
                            char *blad, size_t dl_bledu);

struct odbiornik_s {
    const konf_t *konf;
    j_wartosc *stan;
    transport_fn transport;
    void *transport_ctx;
    int64_t (*teraz)(void *ctx); /* czas systemowy [us] */
    void *zegar_ctx;
    double (*losowosc)(void *ctx);
    /* Zlecenie cyklu wykonawczego; 0 = zlecono. Wynik przychodzi plikiem w <katalog_roboczy>/cykle/. */
    int (*zlec_cykl)(odbiornik_t *o, const char *id, const char *funkcja, int64_t nie_wczesniej_us,
                     int64_t nie_pozniej_us, char *blad,
                     size_t dl_bledu);
    int (*tor_zajety)(odbiornik_t *o);
    pid_t potomek;
    int bledy;
    int odczyt_ok; /* status odczytu dla --raz, niezależny od wyniku adaptera */
    int gotowosc_alarm;
    int ptt_niepewny;
    int blad_stanu;
    int odzyskaj_po_restarcie;
    int sprawdz_zlecone;
    /* Surowa, jeszcze nieprzyjęta koperta 0.2 dla toru zajętego przez wcześniejszy cykl. */
    j_wartosc *odroczona;
    char odroczony_etag[256];
    /* Po atomowym zapisie claimów tylko ten proces ma prawo wydać tę partię. */
    j_wartosc *partia;
    size_t nastepna;
    long long sekwencja_potwierdzenia_partii;

    uint64_t zalogowane[1024];
    size_t n_zalogowanych;
};

const char *odb_sciezka_feedu(const konf_t *k);
int odb_inicjuj(odbiornik_t *o, const konf_t *k, char *blad, size_t dl_bledu);
void odb_zwolnij(odbiornik_t *o);
void odb_przygotuj(odbiornik_t *o);
double odb_jeden_cykl(odbiornik_t *o);
void odb_odbierz_wyniki(odbiornik_t *o);
int odb_petla(odbiornik_t *o, volatile sig_atomic_t *stop);
void odb_wznow_odroczone(odbiornik_t *o);
int odb_sprawdz_gotowosc(odbiornik_t *o);

#endif
