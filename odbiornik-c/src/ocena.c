/* ocena.c - kolejność kontroli jak w reference-client.md i wersji Python (ocen_feed). */
#include "ocena.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "czas.h"
#include "podpis.h"
#include "stan.h"
#include "terc.h"

static const char *const POLA_FEEDU[] = {"profile", "profileVersion", "environment", "dictionaryVersion",
                                         "generatedAt", "sequence", "feedExpiresAt", "activeCommands",
                                         "eventWindow", "signature"};
static const char *const POLA_KOMENDY[] = {"iotCommandId", "commandType", "targetDeviceClass", "signalCode",
                                           "capIdentifier", "capMsgType", "capStatus", "capReferences", "state",
                                           "commandSequence", "replacesCommandIds", "area", "actionNotBefore",
                                           "actionNotAfter", "createdAt"};

int lista_dodaj(lista_t *l, const void *e) {
    if (l->n == l->poj) {
        size_t nowa = l->poj ? l->poj * 2 : 8;
        const void **t = realloc(l->el, nowa * sizeof *t);
        if (!t) return -1;
        l->el = t;
        l->poj = nowa;
    }
    l->el[l->n++] = e;
    return 0;
}

static int zawiera(const lista_t *l, const char *id) {
    for (size_t i = 0; i < l->n; i++)
        if (strcmp((const char *)l->el[i], id) == 0) return 1;
    return 0;
}

void ocena_zwolnij(ocena_t *o) {
    for (size_t i = 0; i < o->pominiete_powod.n; i++) free((void *)o->pominiete_powod.el[i]);
    lista_t *listy[] = {&o->do_uruchomienia, &o->oczekujace, &o->anulowane, &o->przetworzone_anulowania,
                        &o->po_oknie, &o->pominiete_id, &o->pominiete_powod};
    for (size_t i = 0; i < sizeof listy / sizeof *listy; i++) {
        free(listy[i]->el);
        memset(listy[i], 0, sizeof *listy[i]);
    }
}

const char *ocena_funkcja(const char *typ, const char *kod) {
    /* Mapowanie dotyczy profilu 0.1 i słownika 2026.1. Aktualne metadane
       publikuje Operator pod /api/v1/iot/profile i /api/v1/iot/dictionaries. */
    if (!typ || !kod) return NULL;
    if (strcmp(typ, "START") == 0 && strcmp(kod, "SIREN_ALARM_MODULATED_3M") == 0) return "ALARM";
    if (strcmp(typ, "CANCEL_PENDING") == 0 && strcmp(kod, "SIREN_CANCEL_PENDING") == 0) return "ANULOWANIE";
    return NULL;
}

static int odrzuc(ocena_t *o, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(o->powod, sizeof o->powod, fmt, ap);
    va_end(ap);
    o->przyjety = 0;
    return 0;
}

static const char *opis(const j_wartosc *w) {
    const char *t = j_tekst(w);
    return t ? t : "?";
}

static int na_liscie(const char (*lista)[32], size_t n, const char *t) {
    for (size_t i = 0; t && i < n; i++)
        if (strcmp(lista[i], t) == 0) return 1;
    return 0;
}

static void pomin(ocena_t *o, const j_wartosc *k, const char *fmt, ...) {
    char bufor[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bufor, sizeof bufor, fmt, ap);
    va_end(ap);
    char *kopia = strdup(bufor);
    const char *id = j_tekst(j_pole(k, "iotCommandId"));
    if (!kopia) return;
    lista_dodaj(&o->pominiete_id, id ? id : "?");
    lista_dodaj(&o->pominiete_powod, kopia);
}

static int okno(const j_wartosc *k, int64_t *od, int64_t *do_) {
    return czas_iso_parsuj(j_tekst(j_pole(k, "actionNotBefore")), od) ||
           czas_iso_parsuj(j_tekst(j_pole(k, "actionNotAfter")), do_);
}

/* Wspólne kontrole komendy; NULL = przeszła, inaczej zapisuje przyczynę w bufor. */
static const char *podstawa(const j_wartosc *k, const konf_t *konf, char *bufor, size_t dl) {
    int64_t a, b;
    for (size_t i = 0; i < sizeof POLA_KOMENDY / sizeof *POLA_KOMENDY; i++)
        if (!j_pole(k, POLA_KOMENDY[i])) return "komenda_niekompletna";
    const char *id = j_tekst(j_pole(k, "iotCommandId"));
    if (!id || !id[0]) return "komenda_niekompletna";
    const char *klasa = j_tekst(j_pole(k, "targetDeviceClass"));
    if (!klasa || strcmp(klasa, konf->klasa) != 0) {
        snprintf(bufor, dl, "inna_klasa:%s", opis(j_pole(k, "targetDeviceClass")));
        return bufor;
    }
    if (!ocena_funkcja(j_tekst(j_pole(k, "commandType")), j_tekst(j_pole(k, "signalCode")))) {
        snprintf(bufor, dl, "nieznana_para:%s/%s", opis(j_pole(k, "commandType")), opis(j_pole(k, "signalCode")));
        return bufor;
    }
    if (okno(k, &a, &b)) return "zly_format_okna";
    return NULL;
}

static int obejmuje(const j_wartosc *k, const konf_t *konf) {
    const j_wartosc *geokody = j_pole(j_pole(k, "area"), "geocodes");
    if (!geokody || geokody->typ != J_TABLICA) return 0;
    for (size_t g = 0; g < geokody->n_el; g++) {
        const j_wartosc *gk = geokody->el[g];
        if (!terc_nazwa_geokodu(j_tekst(j_pole(gk, "valueName")))) continue; /* SIMC, ULIC: pomijane */
        for (size_t u = 0; u < konf->n_terc; u++)
            if (terc_obszar_obejmuje(j_tekst(j_pole(gk, "value")), konf->terc[u])) return 1;
    }
    return 0;
}

static int64_t horyzont(const j_wartosc *feed) {
    int64_t maks = 0, t;
    const j_wartosc *tab[2] = {j_pole(feed, "activeCommands"), j_pole(feed, "eventWindow")};
    const char *pola[2] = {"actionNotAfter", "expiresAt"};
    if (czas_iso_parsuj(j_tekst(j_pole(feed, "feedExpiresAt")), &t) == 0) maks = t;
    for (int i = 0; i < 2; i++)
        for (size_t e = 0; tab[i] && e < tab[i]->n_el; e++)
            if (czas_iso_parsuj(j_tekst(j_pole(tab[i]->el[e], pola[i])), &t) == 0 && t > maks) maks = t;
    return maks + RETENCJA_US;
}

typedef struct {
    const j_wartosc *k;
    long long klucz;
    int nieliczbowy;
    size_t indeks;
} poz_t;

static int porownaj_poz(const void *a, const void *b) {
    const poz_t *x = a, *y = b;
    if (x->nieliczbowy != y->nieliczbowy) return x->nieliczbowy - y->nieliczbowy;
    if (!x->nieliczbowy && x->klucz != y->klucz) return x->klucz < y->klucz ? -1 : 1;
    return (x->indeks > y->indeks) - (x->indeks < y->indeks); /* sortowanie stabilne */
}

int ocen_feed(const j_wartosc *feed, const j_wartosc *stan, const konf_t *konf, int64_t teraz, ocena_t *o) {
    /* Ocena zwraca plan decyzji. Zapis stanu i wywołanie adaptera następują w odbiornik.c. */
    char brak[256] = "";
    long long seq;
    int64_t wygasa, wygenerowano;
    kr_wpis klucze[K_MAKS_KLUCZY];
    memset(o, 0, sizeof *o);
    if (!feed || feed->typ != J_OBIEKT) return odrzuc(o, "niepoprawny_json");
    for (size_t i = 0; i < sizeof POLA_FEEDU / sizeof *POLA_FEEDU; i++)
        if (!j_pole(feed, POLA_FEEDU[i]))
            snprintf(brak + strlen(brak), sizeof brak - strlen(brak), "%s%s", brak[0] ? "," : "", POLA_FEEDU[i]);
    if (brak[0]) return odrzuc(o, "brak_pol:%s", brak);
    const char *profil = j_tekst(j_pole(feed, "profile"));
    if (!profil || strcmp(profil, PROFIL_IOT) != 0) return odrzuc(o, "inny_profil:%s", opis(j_pole(feed, "profile")));
    const char *srod = j_tekst(j_pole(feed, "environment"));
    if (!srod || strcmp(srod, konf->srodowisko) != 0)
        return odrzuc(o, "inne_srodowisko:%s", opis(j_pole(feed, "environment")));
    if (!na_liscie((const char(*)[32])konf->wersje_profilu, konf->n_wp, j_tekst(j_pole(feed, "profileVersion"))))
        return odrzuc(o, "nieobslugiwana_wersja_profilu:%s", opis(j_pole(feed, "profileVersion")));
    if (!na_liscie((const char(*)[32])konf->wersje_slownika, konf->n_ws, j_tekst(j_pole(feed, "dictionaryVersion"))))
        return odrzuc(o, "nieobslugiwana_wersja_slownika:%s", opis(j_pole(feed, "dictionaryVersion")));
    const j_wartosc *komendy = j_pole(feed, "activeCommands");
    if (komendy->typ != J_TABLICA || j_pole(feed, "eventWindow")->typ != J_TABLICA) return odrzuc(o, "zla_struktura");
    if (!j_calkowita(j_pole(feed, "sequence"), &seq) || seq < 0) return odrzuc(o, "zla_sekwencja");
    if (czas_iso_parsuj(j_tekst(j_pole(feed, "feedExpiresAt")), &wygasa) ||
        czas_iso_parsuj(j_tekst(j_pole(feed, "generatedAt")), &wygenerowano))
        return odrzuc(o, "zly_format_czasu");
    if (teraz >= wygasa) return odrzuc(o, "feed_wygasl");
    if (wygenerowano - teraz > (int64_t)konf->max_rozjazd_s * US_NA_S)
        return odrzuc(o, "feed_z_przyszlosci_sprawdz_zegar");
    if (seq == stan_sekwencja(stan)) return odrzuc(o, "kopia_bez_zmian");
    if (seq < stan_sekwencja(stan)) return odrzuc(o, "sekwencja_starsza_niz_zapisana");
    size_t n_kl = konf_aktywne_klucze(konf, teraz, klucze, K_MAKS_KLUCZY);
    if (!podpis_sprawdz(feed, klucze, n_kl, o->powod, sizeof o->powod)) return 0;

    /* Dopiero po pełnej weryfikacji: kwalifikacja komend. */
    o->przyjety = 1;
    snprintf(o->powod, sizeof o->powod, "ok");
    o->zachowaj_do_us = horyzont(feed);
    poz_t *poz = calloc(komendy->n_el ? komendy->n_el : 1, sizeof *poz);
    size_t n = 0;
    lista_t anulowane_teraz = {0};
    char bufor[160];
    if (!poz) return odrzuc(o, "brak_pamieci");
    for (size_t i = 0; i < komendy->n_el; i++) {
        if (komendy->el[i]->typ != J_OBIEKT) continue;
        poz[n].k = komendy->el[i];
        poz[n].nieliczbowy = !j_calkowita(j_pole(komendy->el[i], "commandSequence"), &poz[n].klucz);
        poz[n].indeks = i;
        n++;
    }
    qsort(poz, n, sizeof *poz, porownaj_poz);

    /* 1. CANCEL_PENDING przed startami: start anulowany w tej samej kopii nie rusza. */
    for (size_t i = 0; i < n; i++) {
        const j_wartosc *k = poz[i].k;
        const char *typ = j_tekst(j_pole(k, "commandType")), *cid = j_tekst(j_pole(k, "iotCommandId"));
        int64_t od, do_;
        if (!typ || strcmp(typ, "CANCEL_PENDING") != 0) continue;
        if (cid && stan_rekord(stan, "komendy", cid)) continue;
        const char *pw = podstawa(k, konf, bufor, sizeof bufor);
        if (pw) {
            pomin(o, k, "%s", pw);
            continue;
        }
        okno(k, &od, &do_);
        if (teraz < od || teraz > do_) {
            pomin(o, k, "anulowanie_poza_oknem");
            continue;
        }
        const j_wartosc *zast = j_pole(k, "replacesCommandIds");
        for (size_t z = 0; zast && zast->typ == J_TABLICA && z < zast->n_el; z++) {
            const char *rid = j_tekst(zast->el[z]);
            int w_kopii = 0;
            if (!rid || stan_rekord(stan, "komendy", rid)) continue; /* nieznany/rozstrzygnięty: no-op */
            lista_dodaj(&anulowane_teraz, rid);
            for (size_t j = 0; j < n; j++) {
                const char *inny = j_tekst(j_pole(poz[j].k, "iotCommandId"));
                if (inny && strcmp(inny, rid) == 0) w_kopii = 1;
            }
            if ((stan_rekord(stan, "oczekujace", rid) || w_kopii) && !zawiera(&o->anulowane, rid))
                lista_dodaj(&o->anulowane, rid);
        }
        lista_dodaj(&o->przetworzone_anulowania, cid);
    }

    /* 2. START. */
    for (size_t i = 0; i < n; i++) {
        const j_wartosc *k = poz[i].k;
        const char *typ = j_tekst(j_pole(k, "commandType")), *cid = j_tekst(j_pole(k, "iotCommandId"));
        int64_t od, do_;
        if (typ && strcmp(typ, "CANCEL_PENDING") == 0) continue;
        if (cid && (stan_rekord(stan, "komendy", cid) || zawiera(&anulowane_teraz, cid))) continue;
        const char *pw = podstawa(k, konf, bufor, sizeof bufor);
        if (pw) {
            pomin(o, k, "%s", pw);
            continue;
        }
        const char *cs = j_tekst(j_pole(k, "capStatus")), *st = j_tekst(j_pole(k, "state"));
        if (!cs || strcmp(cs, "Actual") != 0) {
            pomin(o, k, "capStatus:%s", opis(j_pole(k, "capStatus")));
            continue;
        }
        if (!st || strcmp(st, "Published") != 0) {
            pomin(o, k, "state:%s", opis(j_pole(k, "state")));
            continue;
        }
        if (!obejmuje(k, konf)) {
            pomin(o, k, "poza_obszarem");
            continue;
        }
        okno(k, &od, &do_);
        if (teraz < od) lista_dodaj(&o->oczekujace, k);         /* ocena ponowna w kolejnej kopii */
        else if (teraz > do_) lista_dodaj(&o->po_oknie, cid);   /* równo actionNotAfter jeszcze wykonuje */
        else lista_dodaj(&o->do_uruchomienia, k);
    }
    free(anulowane_teraz.el);
    free(poz);
    return 1;
}
