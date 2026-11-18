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
#include "proces.h"
#include "stan.h"

static const double ODSTEPY_AWARYJNE[] = {30.0, 60.0, 120.0};
#define MAKS_RETRY_AFTER 3600.0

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

static int zlec_audio(odbiornik_t *o, const char *id, const char *funkcja, int64_t nie_pozniej, char *blad, size_t dlb) {
    cykl_zlecenie z = {o->konf, id, funkcja, nie_pozniej, 0, !o->konf->dopusc_http_lokalny};
    pid_t pid = cykl_uruchom_w_tle(&z, blad, dlb);
    if (pid < 0) return -1;
    o->potomek = pid;
    return 0;
}

static int zlec_symulacja(odbiornik_t *o, const char *id, const char *funkcja, int64_t nie_pozniej, char *blad,
                          size_t dlb) {
    cykl_zlecenie z = {o->konf, id, funkcja, nie_pozniej, 1, 0};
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
    if (o->potomek > 0 && waitpid(o->potomek, NULL, WNOHANG) == 0) return 1;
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
    return o->stan ? 0 : -1;
}

void odb_zwolnij(odbiornik_t *o) {
    j_zwolnij(o->stan);
    o->stan = NULL;
}

int odb_sprawdz_gotowosc(odbiornik_t *o) {
    char blad[320];
    pakiet_t p;
    pakiet_plik pp;
    if (strcmp(o->konf->wyjscie_typ, "audio") != 0) return o->gotowosc_alarm = 1;
    int wymagaj = !o->konf->dopusc_http_lokalny;
    if (pakiet_wczytaj(o->konf->audio.pakiet, &p, blad, sizeof blad) ||
        pakiet_sprawdz(&p, "ALARM", wymagaj, &pp, blad, sizeof blad)) {
        dz(D_ERROR, "zdarzenie=GOTOWOSC funkcja=ALARM stan=NIE przyczyna=\"%s\" - nowe odtwarzanie zablokowane",
           blad);
        return o->gotowosc_alarm = 0;
    }
    dz(D_INFO, "zdarzenie=GOTOWOSC funkcja=ALARM stan=TAK plik=%s sha256=%s pakiet=%s format=%s/%dHz/%dkan czas_ms=%lld",
       pp.wpis->nazwa, pp.wpis->sha256, p.wersja, pp.wav.format, pp.wav.fs, pp.wav.kanaly, pp.wpis->czas_ms);
    pakiet_plik_zwolnij(&pp);
    /* ODWOLANIE: wymagane w pakiecie urządzenia (AUDIO-01), choć profil 0.1 IoT Feed go nie zleca */
    if (pakiet_sprawdz(&p, "ODWOLANIE", wymagaj, &pp, blad, sizeof blad) == 0) pakiet_plik_zwolnij(&pp);
    else dz(D_WARNING, "zdarzenie=GOTOWOSC funkcja=ODWOLANIE stan=NIE przyczyna=\"%s\"", blad);
    return o->gotowosc_alarm = 1;
}

/* ---- wyniki cykli ----------------------------------------------------------------- */

void odb_odbierz_wyniki(odbiornik_t *o) {
    char katalog[K_SCIEZKA + 16], sciezka[K_SCIEZKA + 300];
    pid_t pid;
    while ((pid = waitpid(-1, NULL, WNOHANG)) > 0)
        if (pid == o->potomek) o->potomek = 0;
    snprintf(katalog, sizeof katalog, "%s/cykle", o->konf->katalog_roboczy);
    DIR *d = opendir(katalog);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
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
            if (!r) {
                j_ustaw(komendy, id, rekord(o, wynik, o->teraz(o->zegar_ctx) + RETENCJA_US));
                r = j_pole_m(komendy, id);
            }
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
    closedir(d);
}

void odb_przygotuj(odbiornik_t *o) {
    char blad[256];
    int zmiana = 0;
    odb_odbierz_wyniki(o);
    int zajety = o->tor_zajety(o);
    j_wartosc *komendy = stan_sekcja(o->stan, "komendy");
    for (size_t i = 0; komendy && i < komendy->n_par; i++) {
        const char *d = j_tekst(j_pole(komendy->pary[i].w, "decyzja"));
        if (d && (strcmp(d, "w_trakcie") == 0 || strcmp(d, "zlecono") == 0) && !zajety) {
            ustaw_decyzje(komendy->pary[i].w, "wynik_nieznany");
            zmiana = 1;
            dz(D_WARNING, "zdarzenie=WYNIK_NIEZNANY komenda=%s (przerwana praca; bez ponownej emisji)",
               komendy->pary[i].klucz);
        }
    }
    if (zmiana) zapisz(o);
    if (zajety) dz(D_WARNING, "zdarzenie=TOR_ZAJETY - trwa cykl nadzorcy; nowe starty zablokowane do jego końca");
    else if (o->konf->wykonanie && strcmp(o->konf->wyjscie_typ, "audio") == 0 &&
             strcmp(o->konf->audio.ptt_typ, "polecenie") == 0) {
        if (proces_uruchom(o->konf->audio.ptt_wylacz.argv, "-", "", o->konf->audio.ptt_timeout_s, blad, sizeof blad))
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
    o->bledy++;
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

static int jest_json(const http_odp_t *r) {
    const char *t = r->content_type;
    size_t n = strcspn(t, ";");
    while (n && t[n - 1] == ' ') n--;
    return n == 16 && strncasecmp(t, "application/json", 16) == 0;
}

static double retry_after(const char *w, int64_t teraz) {
    int64_t t;
    if (!w[0]) return -1;
    if (strspn(w, "0123456789") == strlen(w)) {
        double v = atof(w);
        return v > MAKS_RETRY_AFTER ? MAKS_RETRY_AFTER : v;
    }
    if (czas_http_parsuj(w, &t)) return -1;
    double v = (double)(t - teraz) / US_NA_S;
    return v < 0 ? 0 : (v > MAKS_RETRY_AFTER ? MAKS_RETRY_AFTER : v);
}

static void wykonaj(odbiornik_t *o, const j_wartosc *k, int64_t horyzont) {
    const char *cid = j_tekst(j_pole(k, "iotCommandId")), *sygnal = j_tekst(j_pole(k, "signalCode"));
    const char *funkcja = ocena_funkcja(j_tekst(j_pole(k, "commandType")), sygnal);
    j_wartosc *komendy = stan_sekcja(o->stan, "komendy"), *obserwacje = stan_sekcja(o->stan, "obserwacje");
    char blad[256];
    int64_t nie_pozniej = 0;
    czas_iso_parsuj(j_tekst(j_pole(k, "actionNotAfter")), &nie_pozniej);
    if (!o->konf->wykonanie) {
        if (!j_pole(obserwacje, cid)) {
            j_wartosc *r = rekord(o, "zakwalifikowana_w_obserwacji", horyzont);
            j_ustaw_tekst(r, "sygnal", sygnal);
            j_ustaw(obserwacje, cid, r);
            zapisz(o);
            dz(D_WARNING, "zdarzenie=OBSERWACJA komenda=%s sygnal=%s - zakwalifikowana, wyjścia wyłączone", cid, sygnal);
        }
        return;
    }
    j_usun(stan_sekcja(o->stan, "oczekujace"), cid);
    if (!o->gotowosc_alarm && !odb_sprawdz_gotowosc(o)) {
        j_ustaw(komendy, cid, rekord(o, "funkcja_niegotowa", horyzont));
        zapisz(o);
        dz(D_ERROR, "zdarzenie=FUNKCJA_NIEGOTOWA komenda=%s funkcja=%s - brak poprawnego pliku, bez odtwarzania", cid,
           funkcja);
        return;
    }
    if (o->tor_zajety(o)) {
        j_ustaw(komendy, cid, rekord(o, "zbieg_z_aktywnym_sygnalem", horyzont));
        zapisz(o);
        dz(D_WARNING, "zdarzenie=ZBIEG_KOMEND komenda=%s - trwa cykl, sygnał nie jest przedłużany", cid);
        return;
    }
    /* Najpierw zapis próby pod iotCommandId. Nadzorca dopisuje wynik osobno,
       więc przerwany odbiór wyniku nie oznacza powtórnego wywołania wyjścia. */
    j_wartosc *r = rekord(o, "w_trakcie", horyzont);
    j_ustaw_tekst(r, "sygnal", sygnal);
    j_ustaw_tekst(r, "funkcja", funkcja);
    j_ustaw(komendy, cid, r);
    if (zapisz(o)) return;
    dz(D_WARNING, "zdarzenie=START_CYKLU komenda=%s funkcja=%s obszar=\"%s\"", cid, funkcja,
       j_tekst(j_pole(j_pole(k, "area"), "areaDesc")) ? j_tekst(j_pole(j_pole(k, "area"), "areaDesc")) : "");
    if (o->zlec_cykl(o, cid, funkcja, nie_pozniej, blad, sizeof blad)) {
        r = j_pole_m(komendy, cid);
        ustaw_decyzje(r, "blad_sterowania");
        j_ustaw_tekst(r, "blad", blad);
        zapisz(o);
        dz(D_ERROR, "zdarzenie=BLAD_STEROWANIA komenda=%s blad=%s (bez automatycznego ponowienia)", cid, blad);
        return;
    }
    r = j_pole_m(komendy, cid);
    if (r && strcmp(j_tekst(j_pole(r, "decyzja")), "w_trakcie") == 0) {
        ustaw_decyzje(r, "zlecono");
        zapisz(o);
    }
}

static int zastosuj(odbiornik_t *o, const ocena_t *oc, const j_wartosc *feed, const char *etag) {
    int64_t teraz = o->teraz(o->zegar_ctx), hor = oc->zachowaj_do_us;
    j_wartosc *komendy = stan_sekcja(o->stan, "komendy"), *ocz = stan_sekcja(o->stan, "oczekujace");
    long long seq = 0;
    for (size_t i = 0; i < oc->anulowane.n; i++) {
        const char *id = oc->anulowane.el[i];
        j_usun(ocz, id);
        j_ustaw(komendy, id, rekord(o, "anulowana", hor));
        dz(D_WARNING, "zdarzenie=START_ANULOWANY komenda=%s (CANCEL_PENDING przed startem)", id);
    }
    for (size_t i = 0; i < oc->przetworzone_anulowania.n; i++)
        j_ustaw(komendy, oc->przetworzone_anulowania.el[i], rekord(o, "anulowanie_przetworzone", hor));
    for (size_t i = 0; i < oc->po_oknie.n; i++) {
        const char *id = oc->po_oknie.el[i];
        j_usun(ocz, id);
        j_ustaw(komendy, id, rekord(o, "po_oknie", hor));
        dz(D_WARNING, "zdarzenie=KOMENDA_PO_OKNIE komenda=%s (za późno na start - brak wykonania)", id);
    }
    for (size_t i = 0; i < oc->oczekujace.n; i++) {
        const j_wartosc *k = oc->oczekujace.el[i];
        const char *id = j_tekst(j_pole(k, "iotCommandId"));
        if (!j_pole(ocz, id))
            dz(D_INFO, "zdarzenie=KOMENDA_OCZEKUJE komenda=%s od=%s", id, j_tekst(j_pole(k, "actionNotBefore")));
        j_wartosc *r = rekord(o, "oczekuje", hor);
        j_ustaw_tekst(r, "actionNotBefore", j_tekst(j_pole(k, "actionNotBefore")));
        j_ustaw(ocz, id, r);
    }
    for (size_t i = 0; i < oc->pominiete_id.n; i++) loguj_raz(o, oc->pominiete_id.el[i], oc->pominiete_powod.el[i]);
    j_calkowita(j_pole(feed, "sequence"), &seq);
    j_ustaw(o->stan, "ostatnia_sekwencja", j_nowa_liczba(seq));
    j_ustaw(o->stan, "ostatni_etag", etag && etag[0] ? j_nowy_tekst(etag) : j_nowy(J_NULL));
    j_ustaw_tekst(o->stan, "feed_wygasa", j_tekst(j_pole(feed, "feedExpiresAt")));
    stan_przytnij(o->stan, teraz);
    if (zapisz(o)) return -1; /* jeden trwały zapis: przyjęcie feedu i decyzje */
    dz(D_DEBUG, "zdarzenie=FEED_PRZYJETY sekwencja=%lld komend=%zu", seq, j_pole(feed, "activeCommands")->n_el);
    for (size_t i = 0; i < oc->do_uruchomienia.n; i++) wykonaj(o, oc->do_uruchomienia.el[i], hor);
    return 0;
}

double odb_jeden_cykl(odbiornik_t *o) {
    /* Ten odczyt czasu decyduje o wysłaniu warunkowego GET. Użycie go także do
       oceny po odebraniu feedu jest ograniczeniem opisanym w ../../WERYFIKACJA.md. */
    const konf_t *k = o->konf;
    int64_t teraz = o->teraz(o->zegar_ctx), wygasa;
    char url[320], blad[256], opis[320];
    const char *etag = NULL, *zap = stan_tekst(o->stan, "ostatni_etag");
    http_odp_t odp;
    ocena_t oc;
    odb_odbierz_wyniki(o);
    if (zap && czas_iso_parsuj(stan_tekst(o->stan, "feed_wygasa"), &wygasa) == 0 && teraz < wygasa)
        etag = zap; /* wygasłej kopii nie odświeża się warunkowo */
    snprintf(url, sizeof url, "%s%s", k->serwer, SCIEZKA_FEED);
    if (o->transport(o->transport_ctx, url, etag, k->timeout_s, &odp, blad, sizeof blad))
        return awaria(o, "blad_sieci", blad);
    double wynik = k->okres_s;
    if (odp.status == 304) {
        dz(D_DEBUG, "zdarzenie=HTTP_304 bez nowej treści");
        o->bledy = 0;
    } else if (odp.status == 429) {
        double ra = retry_after(odp.retry_after, teraz);
        wynik = ra > k->okres_s ? ra : k->okres_s;
        dz(D_WARNING, "zdarzenie=HTTP_429 retry_after=%.0f s - sprawdź liczbę urządzeń za wspólnym adresem", wynik);
    } else if (odp.status >= 500) {
        snprintf(opis, sizeof opis, "http_%ld", odp.status);
        wynik = awaria(o, opis, "serwer niedostępny; stare kopie nie są wykonywane");
    } else if (odp.status == 406) {
        wynik = awaria(o, "http_406", "serwer odrzucił format - sprawdź nagłówek Accept");
    } else if (odp.status != 200) {
        snprintf(opis, sizeof opis, "http_%ld", odp.status);
        wynik = awaria(o, opis, "błąd dostępu albo konfiguracji adresu");
    } else if (!jest_json(&odp)) {
        snprintf(opis, sizeof opis, "Content-Type=%s (strona logowania? proxy?)", odp.content_type);
        wynik = awaria(o, "nie_json", opis);
    } else {
        int64_t data;
        if (odp.date[0] && czas_http_parsuj(odp.date, &data) == 0 &&
            llabs((long long)(teraz - data)) > (long long)k->max_rozjazd_s * US_NA_S) {
            dz(D_ERROR, "zdarzenie=ZEGAR_NIEWIARYGODNY rozjazd=%.0f s - nowe wykonania zablokowane, sprawdź NTP",
               (double)(teraz - data) / US_NA_S);
        } else {
            j_wartosc *feed = j_parsuj(odp.cialo, odp.dl, blad, sizeof blad);
            if (!feed) {
                wynik = awaria(o, "zly_json", blad);
            } else {
                o->bledy = 0;
                ocen_feed(feed, o->stan, k, teraz, &oc);
                if (!oc.przyjety) {
                    long long seq = -1;
                    j_calkowita(j_pole(feed, "sequence"), &seq);
                    dz(strcmp(oc.powod, "kopia_bez_zmian") == 0 ? D_DEBUG : D_WARNING,
                       "zdarzenie=FEED_ODRZUCONY powod=%s sekwencja=%lld", oc.powod, seq);
                } else if (zastosuj(o, &oc, feed, odp.etag)) {
                    wynik = awaria(o, "zapis_stanu", "nie można zapisać stanu");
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
            nastepny = t + (int64_t)(d * US_NA_S);
            continue;
        }
        odb_odbierz_wyniki(o);
        int64_t czekaj = nastepny - t;
        if (czekaj > US_NA_S) czekaj = US_NA_S; /* co sekundę: wyniki cykli */
        struct timespec ts = {(time_t)(czekaj / US_NA_S), (long)(czekaj % US_NA_S) * 1000};
        nanosleep(&ts, NULL); /* SIGTERM przerywa sen */
    }
    return 0;
}
