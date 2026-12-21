/* odbiornik.c - odpowiednik klasy Odbiornik z wersji Python, z cyklem audio w osobnym procesie. */
#include "odbiornik.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "cykl.h"
#include "czas.h"
#include "dziennik.h"
#include "ocena.h"
#include "pakiet.h"
#include "stan.h"

static const double ODSTEPY_AWARYJNE[] = {30.0, 60.0, 120.0};
const char *odb_sciezka_feedu(const konf_t *k) {
    return konf_v02(k) ? "/api/v1/iot/0.2/feed" : SCIEZKA_FEED;
}

static int64_t zegar_systemowy(void *ctx) {
    (void)ctx;
    return czas_systemowy_us();
}

static double los(void *ctx) {
    (void)ctx;
    static unsigned long long x = 0;
    if (!x) x = (unsigned long long)czas_monotoniczny_us() ^ ((unsigned long long)getpid() << 32) ^ 0x9E3779B97F4A7C15ULL;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return (double)(x >> 11) / 9007199254740992.0;
}

static int zapisz(odbiornik_t *o) {
    char blad[256];
    if (stan_zapisz(o->stan, o->konf->plik_stanu, blad, sizeof blad)) {
        o->blad_stanu = 1;
        dz(D_ERROR, "zdarzenie=BLAD_ZAPISU_STANU %s - brak wykonań do czasu naprawy", blad);
        return -1;
    }
    return 0;
}

static j_wartosc *rekord(odbiornik_t *o, const char *decyzja, int64_t horyzont) {
    return stan_nowy_rekord(decyzja, o->teraz(o->zegar_ctx), horyzont);
}

static void ustaw_decyzje(j_wartosc *r, const char *decyzja) {
    j_ustaw_tekst(r, "decyzja", decyzja);
}

/* ---- zlecenie cyklu: domyślne implementacje -------------------------------------- */

static int zlec_audio(odbiornik_t *o, const char *id, const char *funkcja, int64_t nie_wczesniej,
                      int64_t nie_pozniej, char *blad, size_t dlb) {
    cykl_zlecenie z = {o->konf, id, funkcja, nie_pozniej, 0, !o->konf->dopusc_http_lokalny, nie_wczesniej};
    pid_t pid = cykl_uruchom_w_tle(&z, blad, dlb);
    if (pid < 0) return errno == EWOULDBLOCK ? 1 : -1;
    o->potomek = pid;
    return 0;
}

static int zlec_symulacja(odbiornik_t *o, const char *id, const char *funkcja, int64_t nie_wczesniej,
                          int64_t nie_pozniej, char *blad, size_t dlb) {
    cykl_zlecenie z = {o->konf, id, funkcja, nie_pozniej, 1, 0, nie_wczesniej};
    cykl_wynik w;
    memset(&w, 0, sizeof w);
    snprintf(w.wynik, sizeof w.wynik, "symulacja");
    snprintf(w.przyczyna, sizeof w.przyczyna, "wyjscie.typ=symulacja - bez sterowania");
    dz(D_WARNING, "zdarzenie=SYMULACJA_START komenda=%s funkcja=%s", id, funkcja);
    if (cykl_zapisz_wynik(o->konf->katalog_roboczy, &z, &w)) {
        snprintf(blad, dlb, "nie można zapisać wyniku symulacji");
        return -1;
    }
    return 0;
}

static int tor_zajety_domyslnie(odbiornik_t *o) {
    if (o->potomek > 0) return 1;
    return cykl_tor_zajety(o->konf->katalog_roboczy);
}

static int tor_wolny_symulacja(odbiornik_t *o) {
    (void)o;
    return 0;
}

int odb_inicjuj(odbiornik_t *o, const konf_t *k, char *blad, size_t dlb) {
    int brak = 0;
    memset(o, 0, sizeof *o);
    o->konf = k;
    o->transport = http_pobierz;
    o->teraz = zegar_systemowy;
    o->losowosc = los;
    if (strcmp(k->wyjscie_typ, "audio") == 0) {
        o->zlec_cykl = zlec_audio;
        o->tor_zajety = tor_zajety_domyslnie;
    } else {
        o->zlec_cykl = zlec_symulacja;
        o->tor_zajety = tor_wolny_symulacja;
    }
    o->stan = stan_wczytaj(k->plik_stanu, &brak, blad, dlb);
    if (!o->stan) return -1;
    if (stan_przypnij(o->stan, k, 0, blad, dlb)) {
        odb_zwolnij(o);
        return -1;
    }
    return 0;
}

void odb_zwolnij(odbiornik_t *o) {
    j_zwolnij(o->stan);
    j_zwolnij(o->odroczona);
    j_zwolnij(o->partia);
    o->stan = NULL;
    o->odroczona = NULL;
    o->partia = NULL;
}

int odb_sprawdz_gotowosc(odbiornik_t *o) {
    char blad[320];
    pakiet_t p;
    pakiet_plik pp;
    if (strcmp(o->konf->wyjscie_typ, "audio") != 0) return o->gotowosc_alarm = 1;
    int wymagaj = !o->konf->dopusc_http_lokalny;
    if (pakiet_wczytaj(o->konf->audio.pakiet, &p, blad, sizeof blad)) {
        dz(D_ERROR, "zdarzenie=GOTOWOSC stan=NIE przyczyna=%s", blad);
        return o->gotowosc_alarm = 0;
    }
    const char *funkcje[] = {"ALARM", "ODWOLANIE"};
    for (size_t i = 0; i < 2; i++) {
        if (pakiet_sprawdz(&p, funkcje[i], wymagaj, &pp, blad, sizeof blad)) {
            dz(D_ERROR, "zdarzenie=GOTOWOSC funkcja=%s stan=NIE przyczyna=%s", funkcje[i], blad);
            return o->gotowosc_alarm = 0;
        }
        dz(D_INFO, "zdarzenie=GOTOWOSC funkcja=%s stan=TAK plik=%s sha256=%s",
           funkcje[i], pp.wpis->nazwa, pp.wpis->sha256);
        pakiet_plik_zwolnij(&pp);
    }
    return o->gotowosc_alarm = 1;
}

/* ---- wyniki cykli ----------------------------------------------------------------- */

void odb_odbierz_wyniki(odbiornik_t *o) {
    char katalog[K_SCIEZKA + 16], sciezka[K_SCIEZKA + 300];
    if (o->potomek > 0 && waitpid(o->potomek, NULL, WNOHANG) == o->potomek) {
        o->potomek = 0;
        o->sprawdz_zlecone = 1;
    }
    snprintf(katalog, sizeof katalog, "%s/cykle", o->konf->katalog_roboczy);
    DIR *d = opendir(katalog);
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n < 6 || strcmp(e->d_name + n - 5, ".json") != 0) continue;
        snprintf(sciezka, sizeof sciezka, "%s/%s", katalog, e->d_name);
        FILE *f = fopen(sciezka, "rb");
        j_bufor b = {0};
        char kawalek[4096];
        size_t k;
        if (!f) continue;
        while ((k = fread(kawalek, 1, sizeof kawalek, f)) > 0) j_bufor_dopisz(&b, kawalek, k);
        fclose(f);
        j_wartosc *w = b.dane ? j_parsuj(b.dane, b.dl, NULL, 0) : NULL;
        j_bufor_zwolnij(&b);
        const char *id = j_tekst(j_pole(w, "komenda")), *wynik = j_tekst(j_pole(w, "wynik"));
        if (id && wynik) {
            j_wartosc *komendy = stan_sekcja(o->stan, "komendy");
            j_wartosc *r = j_pole_m(komendy, id);
            const char *strumien = j_tekst(j_pole(w, "strumien"));
            const char *plik = j_tekst(j_pole(w, "plik_stanu"));
            const char *wlasny = stan_tekst(o->stan, "strumien");
            int zgodny = strumien && plik && wlasny && !strcmp(strumien, wlasny) && !strcmp(plik, o->konf->plik_stanu);
            int dawny = !plik && !strumien && !konf_v02(o->konf);
            if (!r || (!zgodny && !dawny)) { j_zwolnij(w); continue; }
            if (strcmp(wynik, "blad_zwolnienia_ptt") == 0) o->ptt_niepewny = 1;
            ustaw_decyzje(r, wynik);
            const char *pola[] = {"przyczyna", "ptt_on", "audio_start", "audio_stop", "ptt_off", "plik", "sha256"};
            for (size_t i = 0; i < sizeof pola / sizeof *pola; i++)
                if (j_tekst(j_pole(w, pola[i]))) j_ustaw_tekst(r, pola[i], j_tekst(j_pole(w, pola[i])));
            if (zapisz(o) == 0) {
                unlink(sciezka);
                dz(strcmp(wynik, "wykonany_w_calosci") == 0 || strcmp(wynik, "symulacja") == 0 ? D_WARNING : D_ERROR,
                   "zdarzenie=WYNIK_CYKLU komenda=%s wynik=%s przyczyna=\"%s\"", id, wynik,
                   j_tekst(j_pole(w, "przyczyna")) ? j_tekst(j_pole(w, "przyczyna")) : "-");
            }
        } else {
            dz(D_ERROR, "zdarzenie=WYNIK_CYKLU_NIECZYTELNY plik=%s", sciezka);
        }
        j_zwolnij(w);
    }
    if (d) closedir(d);
    if ((!o->odzyskaj_po_restarcie && !o->sprawdz_zlecone) || o->tor_zajety(o)) return;
    int zmiana = 0;
    j_wartosc *komendy = stan_sekcja(o->stan, "komendy");
    for (size_t i = 0; komendy && i < komendy->n_par; i++) {
        j_wartosc *r = komendy->pary[i].w;
        const char *decyzja = j_tekst(j_pole(r, "decyzja"));
        if (decyzja && (!strcmp(decyzja, "zlecono") || (o->odzyskaj_po_restarcie && !strcmp(decyzja, "w_trakcie")))) {
            ustaw_decyzje(r, "wynik_nieznany");
            dz(D_WARNING, "zdarzenie=WYNIK_NIEZNANY komenda=%s", komendy->pary[i].klucz);
            zmiana = 1;
        }
    }
    if (zmiana) {
        o->ptt_niepewny = 1;
        zapisz(o);
    }
    o->odzyskaj_po_restarcie = 0;
    o->sprawdz_zlecone = 0;
}

void odb_przygotuj(odbiornik_t *o) {
    char blad[256];
    o->odzyskaj_po_restarcie = 1;
    odb_odbierz_wyniki(o);
    int zajety = o->tor_zajety(o);
    if (zajety) dz(D_WARNING, "zdarzenie=TOR_ZAJETY - trwa cykl nadzorcy; nowe starty zablokowane do jego końca");
    else if (o->konf->wykonanie && strcmp(o->konf->wyjscie_typ, "audio") == 0 &&
             strcmp(o->konf->audio.ptt_typ, "polecenie") == 0) {
        o->ptt_niepewny = cykl_potwierdz_off(o->konf, blad, sizeof blad) < 0;
        if (o->ptt_niepewny)
            dz(D_ERROR, "zdarzenie=BLAD_PTT_OFF_PRZY_STARCIE blad=%s", blad);
        else dz(D_INFO, "zdarzenie=PTT_OFF stan bezpieczny przy starcie usługi");
    }
    if (o->konf->wykonanie) odb_sprawdz_gotowosc(o);
}

/* ---- jeden cykl pobrania ------------------------------------------------------------- */

static double awaria(odbiornik_t *o, const char *powod, const char *opis) {
    size_t i = (size_t)o->bledy < 3 ? (size_t)o->bledy : 2;
    double baza = ODSTEPY_AWARYJNE[i] > o->konf->okres_s ? ODSTEPY_AWARYJNE[i] : o->konf->okres_s;
    double czekaj = baza * (0.9 + 0.2 * o->losowosc(o->zegar_ctx));
    if (o->bledy < 3) o->bledy++;
    dz(D_ERROR, "zdarzenie=BLAD_KANALU powod=%s opis=%s ponowienie_za=%.0f s", powod, opis, czekaj);
    return czekaj;
}

static void loguj_raz(odbiornik_t *o, const char *id, const char *powod) {
    uint64_t h = 1469598103934665603ULL;
    for (const char *s = id; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    for (const char *s = powod; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    for (size_t i = 0; i < o->n_zalogowanych; i++)
        if (o->zalogowane[i] == h) return;
    if (o->n_zalogowanych == 1024) o->n_zalogowanych = 0;
    o->zalogowane[o->n_zalogowanych++] = h;
    dz(D_INFO, "zdarzenie=KOMENDA_POMINIETA komenda=%s powod=%s", id, powod);
}

static double retry_after(const char *w, int64_t teraz) {
    int64_t t;
    if (!w[0]) return -1;
    if (strspn(w, "0123456789") == strlen(w)) {
        return strtod(w, NULL);
    }
    if (czas_http_parsuj(w, &t)) return -1;
    double v = (double)(t - teraz) / US_NA_S;
    return v < 0 ? 0 : v;
}

/* Po zachowaniu claimów z kolejki wolno skorzystać tylko temu procesowi. Restart
   rozliczy zlecenia bez wyniku jako wynik nieznany, bez ponownego wydania. */
static void koniec_partii(odbiornik_t *o) {
    j_zwolnij(o->partia);
    o->partia = NULL;
    o->nastepna = 0;
}

static int tor_gotowy(odbiornik_t *o) {
    if (o->tor_zajety(o)) return 0;
    if (strcmp(o->konf->wyjscie_typ, "audio") == 0 &&
        (o->ptt_niepewny || cykl_ptt_niepotwierdzone(o->konf->katalog_roboczy))) {
        char blad[256] = "";
        int wynik = cykl_potwierdz_off(o->konf, blad, sizeof blad);
        o->ptt_niepewny = wynik != 0;
        if (wynik < 0) dz(D_ERROR, "zdarzenie=BLOKADA_PTT_OFF przyczyna=%s", blad);
        return wynik == 0;
    }
    return 1;
}

static int okno_wykonania(const j_wartosc *k, int64_t wygasa, int64_t *od, int64_t *do_) {
    if (czas_iso_parsuj(j_tekst(j_pole(k, "actionNotBefore")), od) ||
        czas_iso_parsuj(j_tekst(j_pole(k, "actionNotAfter")), do_)) return -1;
    /* Koniec okna polecenia jest domknięty. Termin ważności koperty jest otwarty. */
    if (wygasa <= *do_) *do_ = wygasa - 1;
    return 0;
}

static void opracuj_partie(odbiornik_t *o) {
    while (o->partia && o->nastepna < o->partia->n_el && !o->blad_stanu) {
        const j_wartosc *wpis = o->partia->el[o->nastepna], *k = j_pole(wpis, "komenda");
        long long wazna_do;
        const char *id = j_tekst(j_pole(k, "iotCommandId"));
        const char *funkcja = ocena_funkcja(j_tekst(j_pole(k, "commandType")), j_tekst(j_pole(k, "signalCode")));
        j_wartosc *r = j_pole_m(stan_sekcja(o->stan, "komendy"), id);
        int64_t od, do_;
        if (!r || !funkcja || !j_calkowita(j_pole(wpis, "wygasa"), &wazna_do) ||
            okno_wykonania(k, wazna_do, &od, &do_)) {
            o->blad_stanu = 1;
            dz(D_ERROR, "zdarzenie=BLAD_PARTII komenda=%s", id);
            return;
        }
        int64_t teraz = o->teraz(o->zegar_ctx);
        const char *decyzja = NULL;
        if (j_pole(wpis, "anulowana")) decyzja = "anulowana";
        else if (teraz < od || teraz > do_) decyzja = "poza_oknem_przed_wyjsciem";
        else if (!tor_gotowy(o)) {
            if (konf_v02(o->konf)) return;
            decyzja = o->ptt_niepewny ? "blokada_ptt_off" : "zbieg_z_aktywnym_sygnalem";
        } else if (!o->gotowosc_alarm && !odb_sprawdz_gotowosc(o)) decyzja = "funkcja_niegotowa";
        else {
            char blad[256] = "";
            teraz = o->teraz(o->zegar_ctx); /* po sprawdzeniu plików i potwierdzeniu OFF */
            if (teraz < od || teraz > do_) decyzja = "poza_oknem_przed_wyjsciem";
            else {
                int wynik = o->zlec_cykl(o, id, funkcja, od, do_, blad, sizeof blad);
                if (wynik > 0 && konf_v02(o->konf)) return; /* wyścig o tor; adapter jeszcze nie wystartował */
                if (wynik != 0) {
                    decyzja = wynik > 0 ? "zbieg_z_aktywnym_sygnalem" : "blad_sterowania";
                    j_ustaw_tekst(r, "blad", blad);
                } else {
                    decyzja = "zlecono";
                    dz(D_WARNING, "zdarzenie=START_CYKLU komenda=%s funkcja=%s", id, funkcja);
                }
            }
        }
        ustaw_decyzje(r, decyzja);
        if (strcmp(decyzja, "zlecono") != 0)
            dz(D_WARNING, "zdarzenie=BRAK_EMISJI komenda=%s powod=%s", id, decyzja);
        o->nastepna++;
        if (zapisz(o)) return;
    }
    if (o->partia && o->nastepna == o->partia->n_el) koniec_partii(o);
}

static void wycofaj_partie(odbiornik_t *o) {
    if (!o->partia) return;
    for (size_t i = o->nastepna; i < o->partia->n_el; i++) {
        const char *id = j_tekst(j_pole(j_pole(o->partia->el[i], "komenda"), "iotCommandId"));
        dz(D_WARNING, "zdarzenie=BRAK_EMISJI komenda=%s powod=kanal_niedostepny", id);
    }
    koniec_partii(o);
}

/* Dla 0.2 okres retencji wynika z okna konkretnej komendy. Po anulowaniu
   wcześniej zapamiętanego START zachowujemy jego własny termin. */
static int64_t retencja_id(const j_wartosc *id_map, const j_wartosc *oczekujace, const char *id, int64_t domyslna) {
    long long termin;
    if (j_calkowita(j_pole(id_map, id), &termin)) return termin;
    const j_wartosc *poprzedni = j_pole(oczekujace, id);
    int64_t zapisany;
    if (!czas_iso_parsuj(j_tekst(j_pole(poprzedni, "zachowaj_do")), &zapisany)) return zapisany;
    return domyslna;
}

static int zastosuj(odbiornik_t *o, const ocena_t *oc, const j_wartosc *feed, const char *etag) {
    int64_t teraz = o->teraz(o->zegar_ctx), hor = oc->zachowaj_do_us, wygasa;
    if (czas_iso_parsuj(j_tekst(j_pole(feed, "feedExpiresAt")), &wygasa) || teraz >= wygasa) return 0;
    const j_wartosc *aktywne = j_pole(feed, "activeCommands");
    j_wartosc *stan = j_kopia(o->stan), *partia = j_nowy(J_TABLICA), *terminy = j_nowy(J_OBIEKT);
    if (!stan || !partia || !terminy) goto blad;
    j_wartosc *komendy = stan_sekcja(stan, "komendy"), *ocz = stan_sekcja(stan, "oczekujace");
    j_wartosc *obserwacje = stan_sekcja(stan, "obserwacje");
    for (size_t i = 0; konf_v02(o->konf) && i < aktywne->n_el; i++) {
        const j_wartosc *k = aktywne->el[i];
        const char *id = j_tekst(j_pole(k, "iotCommandId"));
        if (j_ustaw(terminy, id, j_nowa_liczba(ocena_retencja(k, o->konf, hor)))) goto blad;
    }
    const lista_t *grupy[] = {&oc->anulowane, &oc->przetworzone_anulowania, &oc->po_oknie};
    const char *decyzje[] = {"anulowana", "anulowanie_przetworzone", "po_oknie"};
    for (size_t g = 0; g < 3; g++) {
        for (size_t i = 0; i < grupy[g]->n; i++) {
            const char *id = grupy[g]->el[i];
            int64_t termin = retencja_id(terminy, ocz, id, hor);
            if (j_ustaw(komendy, id, rekord(o, decyzje[g], termin))) goto blad;
            j_usun(ocz, id);
        }
    }
    for (size_t i = 0; i < oc->oczekujace.n; i++) {
        const j_wartosc *k = oc->oczekujace.el[i];
        const char *id = j_tekst(j_pole(k, "iotCommandId"));
        j_wartosc *r = rekord(o, "oczekuje", ocena_retencja(k, o->konf, hor));
        if (!r) goto blad;
        if (j_ustaw_tekst(r, "actionNotBefore", j_tekst(j_pole(k, "actionNotBefore"))) ||
            j_ustaw_tekst(r, "typ", j_tekst(j_pole(k, "commandType")))) {
            j_zwolnij(r);
            goto blad;
        }
        if (j_ustaw(ocz, id, r)) goto blad;
    }
    for (size_t i = 0; i < oc->pominiete_id.n; i++) loguj_raz(o, oc->pominiete_id.el[i], oc->pominiete_powod.el[i]);
    for (size_t i = 0; i < oc->do_uruchomienia.n; i++) {
        const j_wartosc *k = oc->do_uruchomienia.el[i];
        const char *id = j_tekst(j_pole(k, "iotCommandId")), *sygnal = j_tekst(j_pole(k, "signalCode"));
        if (stan_obsluzone(stan, id) || (!o->konf->wykonanie && j_pole(obserwacje, id))) continue;
        const char *decyzja = o->konf->wykonanie ? "w_trakcie" : "zakwalifikowana_w_obserwacji";
        j_wartosc *r = rekord(o, decyzja, ocena_retencja(k, o->konf, hor));
        if (!r) goto blad;
        if (j_ustaw_tekst(r, "sygnal", sygnal) ||
            j_ustaw_tekst(r, "funkcja", ocena_funkcja(j_tekst(j_pole(k, "commandType")), sygnal))) {
            j_zwolnij(r);
            goto blad;
        }
        if (j_ustaw(o->konf->wykonanie ? komendy : obserwacje, id, r)) goto blad;
        if (o->konf->wykonanie) {
            j_wartosc *wpis = j_nowy(J_OBIEKT);
            if (!wpis || j_ustaw(wpis, "komenda", j_kopia(k)) || j_ustaw(wpis, "wygasa", j_nowa_liczba(wygasa))) {
                j_zwolnij(wpis);
                goto blad;
            }
            if (j_dodaj(partia, wpis)) goto blad;
        }
        j_usun(ocz, id);
        if (!o->konf->wykonanie) dz(D_INFO, "zdarzenie=OBSERWACJA komenda=%s sygnal=%s", id, sygnal);
    }
    long long seq;
    if (!j_calkowita(j_pole(feed, "sequence"), &seq) ||
        j_ustaw(stan, "ostatnia_sekwencja", j_nowa_liczba(seq)) ||
        j_ustaw(stan, "ostatni_etag", etag && etag[0] ? j_nowy_tekst(etag) : j_nowy(J_NULL)) ||
        j_ustaw_tekst(stan, "feed_wygasa", j_tekst(j_pole(feed, "feedExpiresAt")))) goto blad;
    stan_przytnij(stan, teraz);
    char komunikat[256];
    if (o->teraz(o->zegar_ctx) >= wygasa) {
        j_zwolnij(stan); j_zwolnij(partia); j_zwolnij(terminy);
        dz(D_WARNING, "zdarzenie=FEED_ODRZUCONY powod=feed_wygasl");
        return 0;
    }
    if (stan_zapisz(stan, o->konf->plik_stanu, komunikat, sizeof komunikat)) {
        o->blad_stanu = 1;
        dz(D_ERROR, "zdarzenie=BLAD_ZAPISU_STANU %s", komunikat);
        goto blad;
    }
    j_zwolnij(o->stan);
    o->stan = stan;
    dz(D_DEBUG, "zdarzenie=FEED_PRZYJETY sekwencja=%lld komend=%zu", seq, aktywne->n_el);
    o->partia = partia;
    o->nastepna = 0;
    o->sekwencja_potwierdzenia_partii = seq;
    j_zwolnij(terminy);
    if (oc->ostrzezenie_pojemnosci) dz(D_WARNING, "zdarzenie=POJEMNOSC_HISTORII co_najmniej=80%%");
    opracuj_partie(o);
    return 0;
blad:
    j_zwolnij(stan); j_zwolnij(partia); j_zwolnij(terminy);
    return -1;
}

/* Producent dla START wyznacza createdAt i commandSequence w każdej kopii.
   ALL_CLEAR ma stały czas decyzji i zmienny jedynie commandSequence. */
static int ta_sama_komenda(const j_wartosc *a, const j_wartosc *b) {
    if (a->typ != J_OBIEKT || b->typ != J_OBIEKT || a->n_par != b->n_par) return 0;
    const char *typ = j_tekst(j_pole(a, "commandType"));
    for (size_t i = 0; i < a->n_par; i++) {
        const char *pole = a->pary[i].klucz;
        const j_wartosc *druga = j_pole(b, pole);
        if (!druga) return 0;
        if (!strcmp(pole, "commandSequence") || (!strcmp(typ, "START") && !strcmp(pole, "createdAt"))) continue;
        j_bufor x = {0}, y = {0};
        int zgodne = !j_kanoniczny(a->pary[i].w, &x) && !j_kanoniczny(druga, &y) &&
                     x.dl == y.dl && !memcmp(x.dane, y.dane, x.dl);
        j_bufor_zwolnij(&x);
        j_bufor_zwolnij(&y);
        if (!zgodne) return 0;
    }
    return 1;
}

static int anuluje_start(const j_wartosc *k, const char *id, const ocena_t *oc, const konf_t *konf, int64_t teraz) {
    const char *typ = j_tekst(j_pole(k, "commandType")), *cid = j_tekst(j_pole(k, "iotCommandId"));
    if (!typ || strcmp(typ, "CANCEL_PENDING") || !cid || !ocena_lokalna(k, konf)) return 0;
    int64_t od, do_;
    if (okno_wykonania(k, INT64_MAX, &od, &do_) || teraz < od || teraz > do_) return 0;
    /* Tylko ID zakwalifikowane wcześniej dla klasy, TERC, czasu i historii tego odbiornika. */
    size_t indeks = 0;
    while (indeks < oc->przetworzone_anulowania.n && strcmp(oc->przetworzone_anulowania.el[indeks], cid)) indeks++;
    if (indeks == oc->przetworzone_anulowania.n) return 0;
    const j_wartosc *zastepuje = j_pole(k, "replacesCommandIds");
    for (size_t i = 0; zastepuje && i < zastepuje->n_el; i++) {
        const char *wskazany = j_tekst(zastepuje->el[i]);
        if (wskazany && !strcmp(wskazany, id)) return 1;
    }
    return 0;
}

static void potwierdz_partie(odbiornik_t *o, const j_wartosc *feed, const ocena_t *oc) {
    int64_t wygasa, teraz = o->teraz(o->zegar_ctx);
    long long seq;
    if (!o->partia || !j_calkowita(j_pole(feed, "sequence"), &seq) || seq <= o->sekwencja_potwierdzenia_partii ||
        czas_iso_parsuj(j_tekst(j_pole(feed, "feedExpiresAt")), &wygasa) || teraz >= wygasa) return;
    o->sekwencja_potwierdzenia_partii = seq;
    const j_wartosc *aktywne = j_pole(feed, "activeCommands");
    for (size_t i = o->nastepna; i < o->partia->n_el; i++) {
        j_wartosc *wpis = o->partia->el[i];
        const j_wartosc *k = j_pole(wpis, "komenda");
        const char *id = j_tekst(j_pole(k, "iotCommandId"));
        int start = !strcmp(j_tekst(j_pole(k, "commandType")), "START");
        int zgodne = 0, konflikt = 0, anulowane = 0;
        for (size_t j = 0; j < aktywne->n_el; j++) {
            const j_wartosc *nowa = aktywne->el[j];
            if (start && anuluje_start(nowa, id, oc, o->konf, teraz)) anulowane = 1;
            const char *nowe_id = j_tekst(j_pole(nowa, "iotCommandId"));
            if (nowe_id && !strcmp(nowe_id, id)) {
                if (ta_sama_komenda(k, nowa)) zgodne = 1;
                else konflikt = 1;
            }
        }
        if (anulowane) {
            if (j_ustaw(wpis, "anulowana", j_nowy(J_PRAWDA))) o->blad_stanu = 1;
        } else if (zgodne && !konflikt && !j_pole(wpis, "anulowana")) {
            /* Wyłącznie autoryzacja tej pozycji w RAM. Pierwotne okno i zapisany
               claim pozostają niezmienne; po restarcie nie ma kolejki do wznowienia. */
            if (j_ustaw(wpis, "wygasa", j_nowa_liczba(wygasa))) o->blad_stanu = 1;
        }
    }
}

static void zapomnij_odroczona(odbiornik_t *o) {
    j_zwolnij(o->odroczona);
    o->odroczona = NULL;
    o->odroczony_etag[0] = 0;
}

void odb_wznow_odroczone(odbiornik_t *o) {
    if (o->blad_stanu) return;
    opracuj_partie(o);
    if (!o->odroczona) return;
    int64_t teraz = o->teraz(o->zegar_ctx), wygasa;
    if (!czas_iso_parsuj(j_tekst(j_pole(o->odroczona, "feedExpiresAt")), &wygasa) &&
        teraz < wygasa && (o->partia || !tor_gotowy(o))) return;
    ocena_t oc;
    ocen_feed(o->odroczona, o->stan, o->konf, teraz, &oc);
    if (oc.przyjety && !o->partia) zastosuj(o, &oc, o->odroczona, o->odroczony_etag);
    else dz(D_WARNING, "zdarzenie=BRAK_EMISJI odroczona_kopia powod=%s", oc.powod);
    ocena_zwolnij(&oc);
    zapomnij_odroczona(o);
}

double odb_jeden_cykl(odbiornik_t *o) {
    const konf_t *k = o->konf;
    o->odczyt_ok = 0;
    if (o->blad_stanu) return awaria(o, "zapis_stanu", "wymagane odtworzenie z trwałego stanu");
    int64_t teraz = o->teraz(o->zegar_ctx), wygasa;
    char url[320], blad[256], opis[320];
    const char *etag = NULL;
    http_odp_t odp = {0};
    ocena_t oc;
    odb_odbierz_wyniki(o);
    if (o->blad_stanu) return awaria(o, "zapis_stanu", "błąd zapisu historii");
    const char *zap = o->odroczona ? o->odroczony_etag : stan_tekst(o->stan, "ostatni_etag");
    const char *termin = o->odroczona ? j_tekst(j_pole(o->odroczona, "feedExpiresAt")) : stan_tekst(o->stan, "feed_wygasa");
    if (zap && zap[0] && czas_iso_parsuj(termin, &wygasa) == 0 && teraz < wygasa)
        etag = zap;
    snprintf(url, sizeof url, "%s%s", k->serwer, odb_sciezka_feedu(k));
    if (o->transport(o->transport_ctx, url, etag, k->timeout_s, &odp, blad, sizeof blad)) {
        zapomnij_odroczona(o);
        wycofaj_partie(o);
        return awaria(o, "blad_sieci", blad);
    }
    teraz = o->teraz(o->zegar_ctx);
    if (odp.status != 200 && odp.status != 304) {
        zapomnij_odroczona(o);
        wycofaj_partie(o);
    }
    double wynik = k->okres_s;
    if (odp.status == 304) {
        if (!etag || teraz >= wygasa) {
            wynik = awaria(o, "http_304", "brak ważnej kopii dla odpowiedzi warunkowej");
        } else {
            dz(D_DEBUG, "zdarzenie=HTTP_304 bez nowej treści");
            o->odczyt_ok = 1;
            o->bledy = 0;
        }
    } else if (odp.status == 429) {
        double ra = retry_after(odp.retry_after, teraz);
        wynik = ra > k->okres_s ? ra : k->okres_s;
        dz(D_WARNING, "zdarzenie=HTTP_429 retry_after=%.0f s - sprawdź liczbę urządzeń za wspólnym adresem", wynik);
    } else if (odp.status >= 500) {
        snprintf(opis, sizeof opis, "http_%ld", odp.status);
        wynik = awaria(o, opis, "serwer niedostępny; stare kopie nie są wykonywane");
        if (odp.status == 503) {
            double wskazowka = retry_after(odp.retry_after, teraz);
            if (wskazowka > wynik) wynik = wskazowka;
        }
    } else if (odp.status == 406) {
        wynik = awaria(o, "http_406", "serwer odrzucił format - sprawdź nagłówek Accept");
    } else if (odp.status != 200) {
        snprintf(opis, sizeof opis, "http_%ld", odp.status);
        wynik = awaria(o, opis, "błąd dostępu albo konfiguracji adresu");
    } else if (!http_jest_json(&odp)) {
        snprintf(opis, sizeof opis, "Content-Type=%s (strona logowania? proxy?)", odp.content_type);
        wynik = awaria(o, "nie_json", opis);
    } else {
        int64_t data;
        int jest_data = czas_http_parsuj(odp.date, &data) == 0;
        if ((!jest_data && !strcmp(k->srodowisko, "production")) ||
            (jest_data && llabs((long long)(teraz - data)) > (long long)k->max_rozjazd_s * US_NA_S)) {
            zapomnij_odroczona(o);
            wycofaj_partie(o);
            dz(D_ERROR, "zdarzenie=ZEGAR_NIEWIARYGODNY Date=%s - sprawdź Date i NTP", odp.date);
        } else {
            j_wartosc *feed = j_parsuj(odp.cialo, odp.dl, blad, sizeof blad);
            if (!feed) {
                wynik = awaria(o, "zly_json", blad);
            } else {
                o->bledy = 0;
                ocen_feed(feed, o->stan, k, teraz, &oc);
                long long nowa = 0, zapamietana = 0;
                j_calkowita(j_pole(o->odroczona, "sequence"), &zapamietana);
                if (oc.przyjety) j_calkowita(j_pole(feed, "sequence"), &nowa);
                if (!oc.przyjety) {
                    long long seq = -1;
                    j_calkowita(j_pole(feed, "sequence"), &seq);
                    o->odczyt_ok = strcmp(oc.powod, "kopia_bez_zmian") == 0;
                    dz(o->odczyt_ok ? D_DEBUG : D_WARNING,
                       "zdarzenie=FEED_ODRZUCONY powod=%s sekwencja=%lld", oc.powod, seq);
                } else if (o->odroczona && zapamietana > nowa) {
                    dz(D_WARNING, "zdarzenie=FEED_ODRZUCONY powod=starsza_od_odroczonej sekwencja=%lld", nowa);
                } else if (konf_v02(k) && k->wykonanie && (o->partia || !tor_gotowy(o))) {
                    if (!o->odroczona || nowa > zapamietana) {
                        potwierdz_partie(o, feed, &oc);
                        zapomnij_odroczona(o);
                        o->odroczona = feed;
                        feed = NULL;
                        snprintf(o->odroczony_etag, sizeof o->odroczony_etag, "%s", odp.etag);
                    }
                    dz(D_INFO, "zdarzenie=TOR_ZAJETY koperta_odroczona sekwencja=%lld", nowa);
                    o->odczyt_ok = 1;
                } else if (zastosuj(o, &oc, feed, odp.etag)) {
                    wynik = awaria(o, "zapis_stanu", "nie można zapisać stanu");
                } else {
                    long long poprzednia = 0;
                    o->odczyt_ok = stan_sekwencja(o->stan) == nowa;
                    if (j_calkowita(j_pole(o->odroczona, "sequence"), &poprzednia) &&
                        poprzednia <= stan_sekwencja(o->stan)) zapomnij_odroczona(o);
                }
                ocena_zwolnij(&oc);
                j_zwolnij(feed);
            }
        }
    }
    http_odp_zwolnij(&odp);
    return wynik;
}

int odb_petla(odbiornik_t *o, volatile sig_atomic_t *stop) {
    int64_t nastepny = czas_monotoniczny_us() + (int64_t)(o->losowosc(o->zegar_ctx) * o->konf->okres_s * US_NA_S);
    while (!*stop) {
        int64_t t = czas_monotoniczny_us();
        if (t >= nastepny) {
            double d = odb_jeden_cykl(o);
            t = czas_monotoniczny_us();
            nastepny = d >= (double)(INT64_MAX - t) / US_NA_S ? INT64_MAX : t + (int64_t)(d * US_NA_S);
            continue;
        }
        odb_odbierz_wyniki(o);
        odb_wznow_odroczone(o);
        int64_t czekaj = nastepny - t;
        if (czekaj > US_NA_S) czekaj = US_NA_S; /* co sekundę: wyniki cykli */
        struct timespec ts = {(time_t)(czekaj / US_NA_S), (long)(czekaj % US_NA_S) * 1000};
        nanosleep(&ts, NULL); /* SIGTERM przerywa sen */
    }
    return 0;
}
