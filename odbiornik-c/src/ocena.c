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

static const char *const POLA_KOMENDY[] = {"iotCommandId", "commandType", "targetDeviceClass", "signalCode",
                                           "capIdentifier", "capMsgType", "capStatus", "capReferences", "state",
                                           "commandSequence", "replacesCommandIds", "area", "actionNotBefore",
                                           "actionNotAfter", "createdAt"};

int lista_dodaj(lista_t *l, const void *e) {
    if (l->n == l->poj) {
        size_t nowa = l->poj ? l->poj * 2 : 8;
        const void **t = realloc(l->el, nowa * sizeof *t);
        if (!t) { l->blad = 1; return -1; }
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
    /* Rozpoznanie funkcji nie zastępuje przypięcia profilu sprawdzanego w podstawa(). */
    if (!typ || !kod) return NULL;
    if (strcmp(typ, "START") == 0 && strcmp(kod, "SIREN_ALARM_MODULATED_3M") == 0) return "ALARM";
    if (strcmp(typ, "CANCEL_PENDING") == 0 && strcmp(kod, "SIREN_CANCEL_PENDING") == 0) return "ANULOWANIE";
    if (strcmp(typ, "ALL_CLEAR") == 0 && strcmp(kod, "SIREN_ALL_CLEAR_CONTINUOUS_3M") == 0) return "ODWOLANIE";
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

static void pomin(ocena_t *o, const j_wartosc *k, const char *fmt, ...) {
    char bufor[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(bufor, sizeof bufor, fmt, ap);
    va_end(ap);
    char *kopia = strdup(bufor);
    const char *id = j_tekst(j_pole(k, "iotCommandId"));
    if (!kopia) { o->pominiete_powod.blad = 1; return; }
    lista_dodaj(&o->pominiete_id, id ? id : "?");
    if (lista_dodaj(&o->pominiete_powod, kopia)) free(kopia);
}

static int okno(const j_wartosc *k, int64_t *od, int64_t *do_) {
    return czas_iso_parsuj(j_tekst(j_pole(k, "actionNotBefore")), od) ||
           czas_iso_parsuj(j_tekst(j_pole(k, "actionNotAfter")), do_);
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
    if (!obejmuje(k, konf)) return "poza_obszarem";
    const char *typ = j_tekst(j_pole(k, "commandType"));
    if (!ocena_funkcja(typ, j_tekst(j_pole(k, "signalCode"))) ||
        (!konf_v02(konf) && typ && strcmp(typ, "ALL_CLEAR") == 0)) {
        snprintf(bufor, dl, "nieznana_para:%s/%s", opis(j_pole(k, "commandType")), opis(j_pole(k, "signalCode")));
        return bufor;
    }
    if (okno(k, &a, &b)) return "zly_format_okna";
    const char *msg = opis(j_pole(k, "capMsgType"));
    if ((!strcmp(typ, "START") && strcmp(msg, "Alert") && strcmp(msg, "Update")) ||
        (!strcmp(typ, "CANCEL_PENDING") && strcmp(msg, "Cancel"))) {
        snprintf(bufor, dl, "capMsgType:%s", msg);
        return bufor;
    }
    if (strcmp(opis(j_pole(k, "capStatus")), "Actual")) {
        snprintf(bufor, dl, "capStatus:%s", opis(j_pole(k, "capStatus")));
        return bufor;
    }
    if (strcmp(opis(j_pole(k, "state")), "Published")) {
        snprintf(bufor, dl, "state:%s", opis(j_pole(k, "state")));
        return bufor;
    }
    return NULL;
}

int ocena_lokalna(const j_wartosc *k, const konf_t *konf) {
    char powod[160];
    return podstawa(k, konf, powod, sizeof powod) == NULL;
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

int64_t ocena_retencja(const j_wartosc *k, const konf_t *konf, int64_t domyslna) {
    int64_t koniec;
    if (konf_v02(konf) && czas_iso_parsuj(j_tekst(j_pole(k, "actionNotAfter")), &koniec) == 0)
        return koniec + 180LL * US_NA_S + RETENCJA_US;
    return domyslna;
}

static const char *integralnosc_02(const j_wartosc *komendy) {
    for (size_t i = 0; i < komendy->n_el; i++) {
        const j_wartosc *k = komendy->el[i];
        const char *id = j_tekst(j_pole(k, "iotCommandId"));
        const char *typ = j_tekst(j_pole(k, "commandType"));
        int64_t od, do_;
        if (!id || !id[0]) return "command-id-missing";
        if (okno(k, &od, &do_) || od > do_) return "command-window-invalid";
        const j_wartosc *powiazanie = j_pole(k, "announcedCommandId");
        if (typ && !strcmp(typ, "ALL_CLEAR")) {
            if (do_ - od != 300LL * US_NA_S) return "all-clear-window";
            const char *cel = j_tekst(powiazanie);
            const j_wartosc *zast = j_pole(k, "replacesCommandIds");
            if (!cel || !cel[0] || !zast || zast->typ != J_TABLICA || zast->n_el) return "all-clear-reference";
        } else if (powiazanie) return "unexpected-announced-command-id";
    }
    return NULL;
}

typedef struct {
    const j_wartosc *k;
    long long klucz;
    int nieliczbowy;
    int priorytet;
    size_t indeks;
} poz_t;

static int porownaj_poz(const void *a, const void *b) {
    const poz_t *x = a, *y = b;
    if (x->priorytet != y->priorytet) return x->priorytet - y->priorytet;
    if (x->nieliczbowy != y->nieliczbowy) return x->nieliczbowy - y->nieliczbowy;
    if (!x->nieliczbowy && x->klucz != y->klucz) return x->klucz < y->klucz ? -1 : 1;
    return (x->indeks > y->indeks) - (x->indeks < y->indeks); /* sortowanie stabilne */
}

int ocen_feed(const j_wartosc *feed, const j_wartosc *stan, const konf_t *konf, int64_t teraz, ocena_t *o) {
    /* Ocena zwraca plan decyzji. Zapis stanu i wywołanie adaptera następują w odbiornik.c. */
    long long seq;
    int64_t wygasa, wygenerowano;
    kr_wpis klucze[K_MAKS_KLUCZY];
    memset(o, 0, sizeof *o);
    size_t n_kl = konf_aktywne_klucze(konf, teraz, klucze, K_MAKS_KLUCZY);
    if (!podpis_sprawdz(feed, klucze, n_kl, o->powod, sizeof o->powod)) return 0;

    if (strcmp(konf->srodowisko, "demo") && strcmp(konf->srodowisko, "production"))
        return odrzuc(o, "environment-not-configured");
    int v02 = konf_v02(konf);
    if (konf->n_wp != 1 || konf->n_ws != 1 || (!v02 && strcmp(konf->wersje_profilu[0], "0.1")) ||
        strcmp(konf->wersje_slownika[0], v02 ? "2026.2" : "2026.1"))
        return odrzuc(o, "konfiguracja_strumienia");
    if (strcmp(opis(j_pole(feed, "profile")), PROFIL_IOT))
        return odrzuc(o, "inny_profil:%s", opis(j_pole(feed, "profile")));
    if (strcmp(opis(j_pole(feed, "profileVersion")), v02 ? "0.2" : "0.1"))
        return odrzuc(o, "nieobslugiwana_wersja_profilu:%s", opis(j_pole(feed, "profileVersion")));
    if (strcmp(opis(j_pole(feed, "dictionaryVersion")), v02 ? "2026.2" : "2026.1"))
        return odrzuc(o, "nieobslugiwana_wersja_slownika:%s", opis(j_pole(feed, "dictionaryVersion")));
    if (strcmp(opis(j_pole(feed, "environment")), konf->srodowisko))
        return odrzuc(o, "inne_srodowisko:%s", opis(j_pole(feed, "environment")));
    char strumien[112];
    konf_strumien(konf, strumien, sizeof strumien);
    const char *przypiety = stan_tekst(stan, "strumien");
    if (przypiety && strcmp(przypiety, strumien)) return odrzuc(o, "inny_strumien_stanu");
    if (strcmp(konf->klasa, "SIREN_CONTROLLER")) return odrzuc(o, "device-class-invalid");
    if (!konf->n_terc || konf->n_terc > K_MAKS_TERC) return odrzuc(o, "device-teryt-invalid");
    for (size_t i = 0; i < konf->n_terc; i++)
        if (!terc_kod_urzadzenia(konf->terc[i])) return odrzuc(o, "device-teryt-invalid");
    if (czas_iso_parsuj(j_tekst(j_pole(feed, "feedExpiresAt")), &wygasa) ||
        czas_iso_parsuj(j_tekst(j_pole(feed, "generatedAt")), &wygenerowano))
        return odrzuc(o, "zly_format_czasu");
    if (teraz >= wygasa) return odrzuc(o, "feed_wygasl");
    if (wygenerowano - teraz > (int64_t)konf->max_rozjazd_s * US_NA_S)
        return odrzuc(o, "feed_z_przyszlosci_sprawdz_zegar");
    if (!j_calkowita(j_pole(feed, "sequence"), &seq) || seq < 0 || seq >= J_MAKS_CALKOWITA)
        return odrzuc(o, "zla_sekwencja");
    if (seq == stan_sekwencja(stan)) return odrzuc(o, "kopia_bez_zmian");
    if (seq < stan_sekwencja(stan)) return odrzuc(o, "sekwencja_starsza_niz_zapisana");
    const j_wartosc *komendy = j_pole(feed, "activeCommands"), *zdarzenia = j_pole(feed, "eventWindow");
    if (!komendy || komendy->typ != J_TABLICA || !zdarzenia || zdarzenia->typ != J_TABLICA)
        return odrzuc(o, "zla_struktura");
    const char *wada = v02 ? integralnosc_02(komendy) : NULL;
    if (wada) return odrzuc(o, "%s", wada);

    /* Dopiero po pełnej weryfikacji: kwalifikacja komend. */
    o->przyjety = 1;
    snprintf(o->powod, sizeof o->powod, "ok");
    o->zachowaj_do_us = horyzont(feed);
    poz_t *poz = calloc(komendy->n_el ? komendy->n_el : 1, sizeof *poz);
    size_t n = 0;
    lista_t anulowane_teraz = {0}, nowe_id = {0};
    char bufor[160];
    if (!poz) return odrzuc(o, "brak_pamieci");
    for (size_t i = 0; i < komendy->n_el; i++) {
        if (komendy->el[i]->typ != J_OBIEKT) continue;
        poz[n].k = komendy->el[i];
        poz[n].nieliczbowy = !j_calkowita(j_pole(komendy->el[i], "commandSequence"), &poz[n].klucz);
        const char *typ = j_tekst(j_pole(poz[n].k, "commandType"));
        poz[n].priorytet = typ && strcmp(typ, "ALL_CLEAR") == 0 ? 1 : 0;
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
        if (cid && (stan_obsluzone(stan, cid) || zawiera(&nowe_id, cid))) continue;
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
            if (!rid || stan_obsluzone(stan, rid)) continue; /* nieznany/rozstrzygnięty: no-op */
            for (size_t j = 0; j < n && !w_kopii; j++) {
                const j_wartosc *cel = poz[j].k;
                const char *inny = j_tekst(j_pole(cel, "iotCommandId"));
                if (inny && strcmp(inny, rid) == 0 && strcmp(opis(j_pole(cel, "commandType")), "START") == 0 &&
                    ocena_lokalna(cel, konf)) w_kopii = 1;
            }
            const j_wartosc *oczekujacy = stan_rekord(stan, "oczekujace", rid);
            const char *typ_stanu = j_tekst(j_pole(oczekujacy, "typ"));
            int oczekuje_start = oczekujacy && (!typ_stanu || strcmp(typ_stanu, "START") == 0);
            if ((oczekuje_start || w_kopii) && !zawiera(&anulowane_teraz, rid)) {
                lista_dodaj(&anulowane_teraz, rid);
                lista_dodaj(&o->anulowane, rid);
                lista_dodaj(&nowe_id, rid);
            }
        }
        lista_dodaj(&o->przetworzone_anulowania, cid);
        lista_dodaj(&nowe_id, cid);
    }

    /* 2. START, następnie ALL_CLEAR w profilu 0.2. */
    for (size_t i = 0; i < n; i++) {
        const j_wartosc *k = poz[i].k;
        const char *typ = j_tekst(j_pole(k, "commandType")), *cid = j_tekst(j_pole(k, "iotCommandId"));
        int64_t od, do_;
        if (typ && strcmp(typ, "CANCEL_PENDING") == 0) continue;
        if (cid && (stan_obsluzone(stan, cid) || zawiera(&nowe_id, cid))) continue;
        const char *pw = podstawa(k, konf, bufor, sizeof bufor);
        if (pw) {
            pomin(o, k, "%s", pw);
            continue;
        }
        okno(k, &od, &do_);
        if (teraz < od) lista_dodaj(&o->oczekujace, k);         /* ocena ponowna w kolejnej kopii */
        else if (teraz > do_) {
            if (v02) pomin(o, k, "outside-window");
            else lista_dodaj(&o->po_oknie, cid);
        } else {
            lista_dodaj(&nowe_id, cid);
            lista_dodaj(&o->do_uruchomienia, k);
        }
    }
    if (anulowane_teraz.blad || nowe_id.blad || o->do_uruchomienia.blad || o->anulowane.blad ||
        o->oczekujace.blad || o->przetworzone_anulowania.blad || o->po_oknie.blad ||
        o->pominiete_id.blad || o->pominiete_powod.blad) odrzuc(o, "brak_pamieci");
    else if (v02 && stan_pojemnosc(stan, (const char *const *)nowe_id.el, nowe_id.n, &o->ostrzezenie_pojemnosci))
        odrzuc(o, "capacity-exceeded");
    free(nowe_id.el);
    free(anulowane_teraz.el);
    free(poz);
    if (!o->przyjety) ocena_zwolnij(o);
    return o->przyjety;
}
