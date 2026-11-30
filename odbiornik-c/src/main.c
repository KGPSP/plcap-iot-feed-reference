/*
 * main.c - odbiornik publicznego IoT Feed dla sterownika syreny elektronicznej (wariant A), C11 + POSIX.
 *
 *   odbiornik-iot-feed klucz [--serwer URL] [--zapisz-do KATALOG]
 *   odbiornik-iot-feed sprawdz -k KONFIGURACJA
 *   odbiornik-iot-feed pakiet -k KONFIGURACJA
 *   odbiornik-iot-feed analizuj PLIK.wav
 *   odbiornik-iot-feed weryfikuj FEED.json KLUCZ.pem
 *   odbiornik-iot-feed inicjalizuj -k KONFIGURACJA [--wymus]
 *   odbiornik-iot-feed odtworz -k KONFIGURACJA FUNKCJA [--bez-ptt] --potwierdzam
 *   odbiornik-iot-feed uruchom -k KONFIGURACJA [--raz]
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

#include "cykl.h"
#include "czas.h"
#include "dziennik.h"
#include "http.h"
#include "json.h"
#include "konfiguracja.h"
#include "kryptografia.h"
#include "ocena.h"
#include "odbiornik.h"
#include "pakiet.h"
#include "podpis.h"
#include "stan.h"
#include "wav.h"

static volatile sig_atomic_t zatrzymaj = 0;
static void na_sygnal(int s) {
    (void)s;
    zatrzymaj = 1;
}

static int czytaj_plik(const char *sciezka, char **dane, size_t *dl) {
    FILE *f = fopen(sciezka, "rb");
    j_bufor b = {0};
    char kawalek[65536];
    size_t n;
    if (!f) return -1;
    while ((n = fread(kawalek, 1, sizeof kawalek, f)) > 0) j_bufor_dopisz(&b, kawalek, n);
    fclose(f);
    if (!b.dane) j_bufor_dopisz(&b, "", 0);
    *dane = b.dane;
    *dl = b.dl;
    return 0;
}

static j_wartosc *pobierz_json(const char *url, int timeout, http_odp_t *odp, char *blad, size_t dlb) {
    if (http_pobierz(NULL, url, NULL, timeout, odp, blad, dlb)) return NULL;
    if (odp->status != 200) {
        snprintf(blad, dlb, "%s: HTTP %ld", url, odp->status);
        return NULL;
    }
    return j_parsuj(odp->cialo, odp->dl, blad, dlb);
}

static int wynik_linia(int ok, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
static int wynik_linia(int ok, const char *fmt, ...) {
    va_list ap;
    printf("%s", ok ? "[ OK ] " : "[BŁĄD] ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    return ok;
}

/* ---- klucz ---------------------------------------------------------------------- */

static int polecenie_klucz(const char *serwer, const char *zapisz_do) {
    char url[320], blad[256];
    http_odp_t odp;
    int kod = 0;
    snprintf(url, sizeof url, "%s%s", serwer, SCIEZKA_KLUCZ);
    j_wartosc *d = pobierz_json(url, 10, &odp, blad, sizeof blad);
    http_odp_zwolnij(&odp);
    if (!d) {
        fprintf(stderr, "Nie można pobrać kluczy: %s\n", blad);
        return 1;
    }
    printf("Serwer: %s  środowisko: %s  algorytm: %s\n", serwer, j_tekst(j_pole(d, "environment")),
           j_tekst(j_pole(d, "alg")));
    const j_wartosc *poprzednie = j_pole(d, "previous");
    size_t n = 1 + (poprzednie && poprzednie->typ == J_TABLICA ? poprzednie->n_el : 0);
    for (size_t i = 0; i < n; i++) {
        const j_wartosc *w = i == 0 ? j_pole(d, "current") : poprzednie->el[i - 1];
        const char *kid = j_tekst(j_pole(w, "kid")), *pem = j_tekst(j_pole(w, "publicKeyPem"));
        const char *dekl = j_tekst(j_pole(w, "fingerprintSha256")), *wyc = j_tekst(j_pole(w, "retiresAt"));
        char odcisk[65];
        int64_t t;
        if (!kid || !pem) continue;
        kr_klucz *k = kr_klucz_z_pem(pem, strlen(pem), blad, sizeof blad);
        if (!k || kr_odcisk(k, odcisk)) {
            printf("  [%s] %s: materiał nieczytelny (%s)\n", i ? "poprzedni" : "bieżący", kid, blad);
            kr_klucz_zwolnij(k);
            kod = 1;
            continue;
        }
        kr_klucz_zwolnij(k);
        int wycofany = wyc && czas_data_parsuj(wyc, &t) == 0 && t <= czas_systemowy_us();
        int zgodny = dekl && strcasecmp(dekl, odcisk) == 0;
        printf("  [%s] kid=%s aktywowany=%s wycofanie=%s%s\n", i ? "poprzedni" : "bieżący", kid,
               j_tekst(j_pole(w, "activatedAt")) ? j_tekst(j_pole(w, "activatedAt")) : "-", wyc ? wyc : "-",
               wycofany ? "  (WYCOFANY - nie dodawać)" : "");
        printf("      odcisk SHA-256 SPKI DER: %s (%s)\n", odcisk, zgodny ? "zgodny z deklarowanym" : "NIEZGODNY z deklarowanym");
        if (!zgodny) kod = 1;
        if (zapisz_do && !wycofany) {
            char sciezka[K_SCIEZKA];
            snprintf(sciezka, sizeof sciezka, "%s/%s.pem", zapisz_do, kid);
            FILE *f = fopen(sciezka, "w");
            if (f && fprintf(f, "%s\n", pem) > 0) printf("      zapisano: %s\n", sciezka);
            if (f) fclose(f);
        }
    }
    printf("\nPrzed wpisaniem klucza do konfiguracji potwierdź odcisk POZA tym kanałem (administrator KG PSP / "
           "koordynator SOIA). Odpowiedź serwera nie jest zatwierdzeniem.\n");
    j_zwolnij(d);
    return kod;
}

/* ---- sprawdz -------------------------------------------------------------------- */

static int polecenie_sprawdz(const konf_t *k) {
    char url[320], blad[256];
    http_odp_t odp;
    int ok = 1;
    kr_wpis klucze[K_MAKS_KLUCZY];
    snprintf(url, sizeof url, "%s%s", k->serwer, konf_v02(k) ? "/api/v1/iot/0.2/profile" : SCIEZKA_PROFIL);
    j_wartosc *p = pobierz_json(url, k->timeout_s, &odp, blad, sizeof blad);
    http_odp_zwolnij(&odp);
    if (p) {
        const char *wersja = j_tekst(j_pole(p, "profileVersion"));
        int zna = 0;
        for (size_t i = 0; wersja && i < k->n_wp; i++) zna |= strcmp(k->wersje_profilu[i], wersja) == 0;
        ok &= wynik_linia(zna && j_tekst(j_pole(p, "profile")) && strcmp(j_tekst(j_pole(p, "profile")), PROFIL_IOT) == 0,
                          "profil %s %s", j_tekst(j_pole(p, "profile")), wersja ? wersja : "?");
    } else {
        ok &= wynik_linia(0, "profil: %s", blad);
    }
    j_zwolnij(p);
    snprintf(url, sizeof url, "%s%s", k->serwer, konf_v02(k) ? "/api/v1/iot/0.2/dictionaries" : SCIEZKA_SLOWNIKI);
    p = pobierz_json(url, k->timeout_s, &odp, blad, sizeof blad);
    http_odp_zwolnij(&odp);
    const char *slownik = j_tekst(j_pole(p, "dictionaryVersion"));
    int zna = 0;
    for (size_t i = 0; slownik && i < k->n_ws; i++) zna |= strcmp(k->wersje_slownika[i], slownik) == 0;
    ok &= wynik_linia(zna, "słownik %s", slownik ? slownik : blad);
    j_zwolnij(p);
    snprintf(url, sizeof url, "%s%s", k->serwer, SCIEZKA_KLUCZ);
    p = pobierz_json(url, k->timeout_s, &odp, blad, sizeof blad);
    http_odp_zwolnij(&odp);
    const char *biezacy = j_tekst(j_pole(j_pole(p, "current"), "kid"));
    size_t n_kl = konf_aktywne_klucze(k, czas_systemowy_us(), klucze, K_MAKS_KLUCZY);
    zna = 0;
    for (size_t i = 0; biezacy && i < n_kl; i++) zna |= strcmp(klucze[i].kid, biezacy) == 0;
    ok &= wynik_linia(zna, "serwer podpisuje kluczem %s; w konfiguracji aktywnych kluczy: %zu", biezacy ? biezacy : "?", n_kl);
    j_zwolnij(p);

    snprintf(url, sizeof url, "%s%s", k->serwer, odb_sciezka_feedu(k));
    if (http_pobierz(NULL, url, NULL, k->timeout_s, &odp, blad, sizeof blad)) {
        wynik_linia(0, "pobranie feedu: %s", blad);
        return 1;
    }
    ok &= wynik_linia(odp.status == 200, "feed: HTTP %ld, %s", odp.status, odp.content_type);
    int64_t teraz = czas_systemowy_us(), data;
    int jest_data = odp.date[0] && czas_http_parsuj(odp.date, &data) == 0;
    double rozjazd = jest_data ? (double)(teraz - data) / US_NA_S : 0;
    ok &= wynik_linia(jest_data && rozjazd < k->max_rozjazd_s && rozjazd > -k->max_rozjazd_s,
                      "zegar urządzenia względem nagłówka Date: %.1f s", rozjazd);
    j_wartosc *feed = odp.status == 200 ? j_parsuj(odp.cialo, odp.dl, blad, sizeof blad) : NULL;
    http_odp_zwolnij(&odp);
    if (feed) {
        j_wartosc *stan = stan_nowy(teraz);
        ocena_t oc;
        ocen_feed(feed, stan, k, teraz, &oc);
        ok &= wynik_linia(oc.przyjety, "weryfikacja feedu (profil, środowisko, wersje, czas, podpis): %s", oc.powod);
        if (oc.przyjety) {
            long long seq = 0;
            j_calkowita(j_pole(feed, "sequence"), &seq);
            printf("       sekwencja=%lld wygenerowano=%s ważny_do=%s kid=%s\n", seq,
                   j_tekst(j_pole(feed, "generatedAt")), j_tekst(j_pole(feed, "feedExpiresAt")),
                   j_tekst(j_pole(j_pole(feed, "signature"), "kid")));
            printf("       activeCommands=%zu eventWindow=%zu\n", j_pole(feed, "activeCommands")->n_el,
                   j_pole(feed, "eventWindow")->n_el);
            for (size_t i = 0; i < oc.do_uruchomienia.n; i++)
                printf("       KWALIFIKUJE SIĘ DO WYKONANIA: %s\n",
                       j_tekst(j_pole(oc.do_uruchomienia.el[i], "iotCommandId")));
            for (size_t i = 0; i < oc.pominiete_id.n; i++)
                printf("       pominięta: %s (%s)\n", (const char *)oc.pominiete_id.el[i],
                       (const char *)oc.pominiete_powod.el[i]);
        }
        ocena_zwolnij(&oc);
        j_zwolnij(stan);
        j_zwolnij(feed);
    } else {
        ok &= wynik_linia(0, "JSON feedu: %s", blad);
    }
    printf("TERC urządzenia:");
    for (size_t i = 0; i < k->n_terc; i++) printf(" %s", k->terc[i]);
    printf("  tryb: %s  wyjście: %s\n", k->wykonanie ? "wykonanie" : "obserwacja", k->wyjscie_typ);
    return ok ? 0 : 1;
}

/* ---- pakiet i analizuj --------------------------------------------------------------- */

static void drukuj_analize(const wav_info *w) {
    wav_analiza a;
    if (wav_analizuj(w, &a)) {
        printf("       analiza: błąd (wartości spoza zakresu)\n");
        return;
    }
    printf("       format %s, %d Hz, %d kan.; czas %.2f s; szczyt %.1f dBFS; RMS %.1f dBFS; cisza %.0f %%%s\n",
           w->format, w->fs, w->kanaly, a.czas_s, a.szczyt_dbfs, a.rms_dbfs, a.udzial_ciszy * 100,
           w->kanaly == 2 ? (a.kanaly_zgodne ? "; kanały zgodne" : "; KANAŁY RÓŻNE") : "");
    if (a.modulowany)
        printf("       struktura: MODULOWANY, pasmo %.0f-%.0f Hz, okres przebiegu %.1f s\n", a.f_min_hz, a.f_max_hz,
               a.okres_modulacji_s);
    else
        printf("       struktura: CIĄGŁY, mediana %.0f Hz (5-95 %%: %.0f-%.0f Hz)%s\n", a.f_mediana_hz, a.f_min_hz,
               a.f_max_hz, a.udzial_ciszy > 0.05 ? ", Z PRZERWAMI" : "");
}

static int polecenie_pakiet(const konf_t *k) {
    pakiet_t p;
    char blad[320];
    int ok = 1;
    if (strcmp(k->wyjscie_typ, "audio") != 0) {
        fprintf(stderr, "wyjscie.typ nie jest 'audio' - brak pakietu do sprawdzenia\n");
        return 1;
    }
    if (pakiet_wczytaj(k->audio.pakiet, &p, blad, sizeof blad)) {
        wynik_linia(0, "%s", blad);
        return 1;
    }
    printf("Pakiet %s (%s), funkcji: %zu\n", p.wersja, k->audio.pakiet, p.n);
    const char *wymagane[] = {"ALARM", "ODWOLANIE"};
    for (size_t i = 0; i < 2; i++) {
        pakiet_plik pp;
        int wynik = pakiet_sprawdz(&p, wymagane[i], !k->dopusc_http_lokalny, &pp, blad, sizeof blad) == 0;
        ok &= wynik_linia(wynik, "%s -> %s %s", wymagane[i], wynik ? pp.wpis->nazwa : "-", wynik ? "(rozmiar, SHA-256, dekodowanie, parametry, czas zgodne)" : blad);
        if (wynik) {
            drukuj_analize(&pp.wav);
            pakiet_plik_zwolnij(&pp);
        }
    }
    return ok ? 0 : 1;
}

static int polecenie_analizuj(const char *sciezka) {
    char *dane;
    size_t dl;
    char blad[256], sha[65];
    wav_info w;
    if (czytaj_plik(sciezka, &dane, &dl)) {
        fprintf(stderr, "Nie można odczytać %s\n", sciezka);
        return 1;
    }
    kr_sha256_hex(dane, dl, sha);
    printf("%s\n       SHA-256 %s, %zu B\n", sciezka, sha, dl);
    int kod = wav_parsuj((unsigned char *)dane, dl, &w, blad, sizeof blad);
    if (kod) printf("       błąd: %s\n", blad);
    else drukuj_analize(&w);
    free(dane);
    return kod ? 1 : 0;
}

/* ---- weryfikuj ------------------------------------------------------------------------- */

static int polecenie_weryfikuj(const char *plik_feedu, const char *plik_pem) {
    char *dane = NULL, *pem = NULL, blad[256], powod[128], odcisk[65];
    size_t dl, dl_pem;
    if (czytaj_plik(plik_feedu, &dane, &dl) || czytaj_plik(plik_pem, &pem, &dl_pem)) {
        fprintf(stderr, "Nie można odczytać plików\n");
        return 2;
    }
    j_wartosc *feed = j_parsuj(dane, dl, blad, sizeof blad);
    kr_klucz *k = kr_klucz_z_pem(pem, dl_pem, blad, sizeof blad);
    free(dane);
    free(pem);
    if (!feed || !k) {
        fprintf(stderr, "Błąd: %s\n", blad);
        j_zwolnij(feed);
        kr_klucz_zwolnij(k);
        return 2;
    }
    kr_odcisk(k, odcisk);
    const char *kid = j_tekst(j_pole(j_pole(feed, "signature"), "kid"));
    kr_wpis wpis = {kid ? kid : "", k};
    int ok = podpis_sprawdz(feed, &wpis, 1, powod, sizeof powod);
    printf("klucz: odcisk SHA-256 %s\npodpis feedu (kid=%s): %s\n", odcisk, kid ? kid : "?", ok ? "POPRAWNY" : powod);
    j_zwolnij(feed);
    kr_klucz_zwolnij(k);
    return ok ? 0 : 1;
}

/* ---- inicjalizuj ------------------------------------------------------------------------- */

static int polecenie_inicjalizuj(const konf_t *k, int wymus) {
    char url[320], blad[256];
    int brak = 0;
    j_wartosc *poprzedni = stan_wczytaj(k->plik_stanu, &brak, blad, sizeof blad);
    if (!brak && !wymus) {
        fprintf(stderr, "Plik stanu %s już istnieje. Ponowna inicjalizacja wymaga --wymus.\n", k->plik_stanu);
        j_zwolnij(poprzedni);
        return 2;
    }
    if (!brak && !poprzedni && konf_v02(k)) {
        fprintf(stderr, "Nie można odtworzyć trwałej historii strumienia 0.2: %s\n", blad);
        return 1;
    }
    if (poprzedni && stan_przypnij(poprzedni, k, 0, blad, sizeof blad)) {
        fprintf(stderr, "%s\n", blad);
        j_zwolnij(poprzedni);
        return 1;
    }
    http_odp_t odp;
    snprintf(url, sizeof url, "%s%s", k->serwer, odb_sciezka_feedu(k));
    if (http_pobierz(NULL, url, NULL, k->timeout_s, &odp, blad, sizeof blad) || odp.status != 200) {
        fprintf(stderr, "Nie można pobrać feedu: %s\n", odp.status ? "HTTP" : blad);
        http_odp_zwolnij(&odp);
        j_zwolnij(poprzedni);
        return 1;
    }
    int64_t teraz = czas_systemowy_us();
    j_wartosc *feed = j_parsuj(odp.cialo, odp.dl, blad, sizeof blad), *pusty = stan_nowy(teraz);
    ocena_t oc;
    if (!pusty || stan_przypnij(pusty, k, 1, blad, sizeof blad)) {
        j_zwolnij(poprzedni);
        j_zwolnij(pusty);
        j_zwolnij(feed);
        http_odp_zwolnij(&odp);
        return 1;
    }
    ocen_feed(feed, pusty, k, teraz, &oc);
    if (!oc.przyjety) {
        fprintf(stderr, "Feed odrzucony (%s) - stan nie został utworzony\n", oc.powod);
        ocena_zwolnij(&oc);
        j_zwolnij(feed);
        j_zwolnij(pusty);
        j_zwolnij(poprzedni);
        http_odp_zwolnij(&odp);
        return 1;
    }
    j_wartosc *stan = poprzedni ? poprzedni : pusty;
    long long seq = 0;
    j_calkowita(j_pole(feed, "sequence"), &seq);
    int kod = -1;
    const j_wartosc *komendy = j_pole(feed, "activeCommands");
    const char **ids = calloc(komendy->n_el ? komendy->n_el : 1, sizeof *ids);
    if (!ids) goto koniec;
    size_t n = 0;
    for (size_t i = 0; i < komendy->n_el; i++) {
        const char *id = j_tekst(j_pole(komendy->el[i], "iotCommandId"));
        if (id && ocena_lokalna(komendy->el[i], k)) ids[n++] = id;
    }
    int ostrz = 0;
    if (konf_v02(k) && stan_pojemnosc(stan, ids, n, &ostrz)) {
        fprintf(stderr, "capacity-exceeded\n");
        goto koniec;
    }
    if (ostrz) fprintf(stderr, "Wykorzystano co najmniej 80%% pojemności historii.\n");
    if (seq < stan_sekwencja(stan)) {
        fprintf(stderr, "Feed starszy od zachowanego stanu.\n");
        goto koniec;
    }
    if (j_ustaw(stan, "ostatnia_sekwencja", j_nowa_liczba(seq)) ||
        j_ustaw(stan, "ostatni_etag", odp.etag[0] ? j_nowy_tekst(odp.etag) : j_nowy(J_NULL)) ||
        j_ustaw_tekst(stan, "feed_wygasa", j_tekst(j_pole(feed, "feedExpiresAt")))) goto koniec;
    size_t zastane = 0;
    for (size_t i = 0; i < komendy->n_el; i++) {
        const j_wartosc *komenda = komendy->el[i];
        const char *id = j_tekst(j_pole(komenda, "iotCommandId"));
        if (id && ocena_lokalna(komenda, k) && !stan_obsluzone(stan, id)) {
            int64_t termin = ocena_retencja(komenda, k, oc.zachowaj_do_us);
            if (j_ustaw(stan_sekcja(stan, "komendy"), id, stan_nowy_rekord("zastana_przy_inicjalizacji", teraz, termin)))
                goto koniec;
            zastane++;
        }
    }
    int64_t wygasa;
    if (czas_iso_parsuj(j_tekst(j_pole(feed, "feedExpiresAt")), &wygasa) || czas_systemowy_us() >= wygasa) {
        fprintf(stderr, "Kopia wygasła podczas inicjalizacji.\n");
        goto koniec;
    }
    if (!brak) {
        char kopia[K_SCIEZKA + 64], znacznik[32];
        czas_iso_formatuj(czas_systemowy_us(), znacznik);
        snprintf(kopia, sizeof kopia, "%s.bak-%s-%ld", k->plik_stanu, znacznik, (long)getpid());
        if (link(k->plik_stanu, kopia)) {
            fprintf(stderr, "Nie można utworzyć kopii poprzedniego stanu: %s\n", strerror(errno));
            goto koniec;
        }
        printf("Poprzedni stan zachowano w %s\n", kopia);
    }
    kod = stan_zapisz(stan, k->plik_stanu, blad, sizeof blad);
    if (kod) fprintf(stderr, "%s\n", blad);
    else printf("Utworzono stan %s: sekwencja=%lld, komendy zastane (nie zostaną wykonane)=%zu\n", k->plik_stanu,
                stan_sekwencja(stan), zastane);
koniec:
    free(ids);
    ocena_zwolnij(&oc);
    j_zwolnij(feed);
    j_zwolnij(pusty);
    j_zwolnij(poprzedni);
    http_odp_zwolnij(&odp);
    return kod ? 1 : 0;
}

/* ---- odtworz i uruchom --------------------------------------------------------------- */

static int polecenie_odtworz(const konf_t *k, const char *funkcja, int bez_ptt) {
    char id[64];
    cykl_wynik w;
    if (strcmp(k->wyjscie_typ, "audio") != 0) {
        fprintf(stderr, "wyjscie.typ nie jest 'audio'\n");
        return 2;
    }
    snprintf(id, sizeof id, "lokalne-%lld", (long long)(czas_systemowy_us() / US_NA_S));
    cykl_zlecenie z = {k, id, funkcja, 0, bez_ptt, !k->dopusc_http_lokalny, 0};
    int kod = cykl_wykonaj(&z, &w);
    printf("wynik: %s (%s), czas audio %lld ms, ramek %zu/%zu\n", w.wynik, w.przyczyna, w.czas_audio_ms, w.ramek,
           w.ramek_pliku);
    return kod ? 1 : 0;
}

static int polecenie_uruchom(const konf_t *k, int raz) {
    char blad[256];
    odbiornik_t o;
    if (odb_inicjuj(&o, k, blad, sizeof blad)) {
        dz(D_ERROR, "%s", blad);
        return 2;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = na_sygnal; /* bez SA_RESTART: sygnał przerywa sen pętli */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    odb_przygotuj(&o);
    char terc[K_MAKS_TERC * 8 + 1] = "";
    for (size_t i = 0; i < k->n_terc; i++) snprintf(terc + strlen(terc), sizeof terc - strlen(terc), "%s%s", i ? "," : "", k->terc[i]);
    dz(D_INFO, "zdarzenie=START_USLUGI wersja=%s tryb=%s terc=%s okres=%ds wyjscie=%s serwer=%s", WERSJA_ODBIORNIKA,
       k->wykonanie ? "wykonanie" : "obserwacja", terc, k->okres_s, k->wyjscie_typ, k->serwer);
    if (raz) {
        odb_jeden_cykl(&o);
        /* Jedno pobranie może zarezerwować więcej niż jedną komendę. Dokończ
           tylko decyzje z tej koperty, dopóki jej termin pozwala na wyjście. */
        while (!zatrzymaj && !o.blad_stanu && (o.odroczona || o.partia)) {
            struct timespec przerwa = {0, 100000000};
            nanosleep(&przerwa, NULL);
            odb_odbierz_wyniki(&o);
            odb_wznow_odroczone(&o);
        }
    } else odb_petla(&o, &zatrzymaj);
    if (o.tor_zajety(&o))
        dz(D_WARNING, "zdarzenie=CYKL_KONTYNUOWANY - rozpoczęty sygnał dokończy nadzorca cyklu (FUN-06)");
    dz(D_INFO, "zdarzenie=STOP_USLUGI");
    odb_zwolnij(&o);
    return 0;
}

static void uzycie(void) {
    fprintf(stderr,
            "Odbiornik publicznego IoT Feed PL-CAP (wariant A), wersja %s\n"
            "  klucz [--serwer URL] [--zapisz-do KATALOG]\n"
            "  sprawdz -k KONFIGURACJA\n"
            "  pakiet -k KONFIGURACJA\n"
            "  analizuj PLIK.wav\n"
            "  weryfikuj FEED.json KLUCZ.pem\n"
            "  inicjalizuj -k KONFIGURACJA [--wymus]\n"
            "  odtworz -k KONFIGURACJA ALARM|ODWOLANIE [--bez-ptt] --potwierdzam\n"
            "  uruchom -k KONFIGURACJA [--raz]\n"
            "Opcje ogólne: --debug, --wersja\n",
            WERSJA_ODBIORNIKA);
}

int main(int argc, char **argv) {
    const char *polecenie = NULL, *plik_konf = NULL, *serwer = "https://alarm.soia.info", *zapisz_do = NULL;
    const char *argumenty[2] = {NULL, NULL};
    int n_arg = 0, wymus = 0, raz = 0, bez_ptt = 0, potwierdzam = 0;
    char blad[512], adres[256];
    konf_t k;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "--debug") == 0) dziennik_prog = D_DEBUG;
        else if (strcmp(a, "--wersja") == 0) {
            printf("%s\n", WERSJA_ODBIORNIKA);
            return 0;
        } else if ((strcmp(a, "-k") == 0 || strcmp(a, "--konfiguracja") == 0) && i + 1 < argc) plik_konf = argv[++i];
        else if (strcmp(a, "--serwer") == 0 && i + 1 < argc) serwer = argv[++i];
        else if (strcmp(a, "--zapisz-do") == 0 && i + 1 < argc) zapisz_do = argv[++i];
        else if (strcmp(a, "--wymus") == 0) wymus = 1;
        else if (strcmp(a, "--raz") == 0) raz = 1;
        else if (strcmp(a, "--bez-ptt") == 0) bez_ptt = 1;
        else if (strcmp(a, "--potwierdzam") == 0) potwierdzam = 1;
        else if (!polecenie) polecenie = a;
        else if (n_arg < 2) argumenty[n_arg++] = a;
        else {
            uzycie();
            return 2;
        }
    }
    if (!polecenie) {
        uzycie();
        return 2;
    }
    if (strcmp(polecenie, "analizuj") == 0 && n_arg == 1) return polecenie_analizuj(argumenty[0]);
    if (strcmp(polecenie, "weryfikuj") == 0 && n_arg == 2) return polecenie_weryfikuj(argumenty[0], argumenty[1]);
    if (http_globalny_start()) {
        fprintf(stderr, "Nie można zainicjować libcurl\n");
        return 2;
    }
    if (strcmp(polecenie, "klucz") == 0) {
        if (konf_sprawdz_serwer(serwer, 1, adres, sizeof adres, blad, sizeof blad)) {
            fprintf(stderr, "%s\n", blad);
            return 2;
        }
        return polecenie_klucz(adres, zapisz_do);
    }
    if (!plik_konf) {
        uzycie();
        return 2;
    }
    if (konf_wczytaj(plik_konf, &k, blad, sizeof blad)) {
        dz(D_ERROR, "%s", blad);
        return 2;
    }
    int blokada = -1;
    if (!strcmp(polecenie, "uruchom") || !strcmp(polecenie, "inicjalizuj")) {
        char sciezka[K_SCIEZKA + 8];
        snprintf(sciezka, sizeof sciezka, "%s.lock", k.plik_stanu);
        blokada = open(sciezka, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (blokada < 0 || flock(blokada, LOCK_EX | LOCK_NB) != 0) {
            fprintf(stderr, "Nie można zablokować stanu %s: %s\n", k.plik_stanu, strerror(errno));
            if (blokada >= 0) close(blokada);
            konf_zwolnij(&k);
            return 2;
        }
    }
    int kod = 2;
    if (strcmp(polecenie, "sprawdz") == 0) kod = polecenie_sprawdz(&k);
    else if (strcmp(polecenie, "pakiet") == 0) kod = polecenie_pakiet(&k);
    else if (strcmp(polecenie, "inicjalizuj") == 0) kod = polecenie_inicjalizuj(&k, wymus);
    else if (strcmp(polecenie, "uruchom") == 0) kod = polecenie_uruchom(&k, raz);
    else if (strcmp(polecenie, "odtworz") == 0 && n_arg == 1) {
        if (!potwierdzam) fprintf(stderr, "Odtworzenie może uruchomić syrenę. Dodaj --potwierdzam (i --bez-ptt dla odsłuchu bez emisji).\n");
        else kod = polecenie_odtworz(&k, argumenty[0], bez_ptt);
    } else uzycie();
    if (blokada >= 0) close(blokada);
    konf_zwolnij(&k);
    return kod;
}
