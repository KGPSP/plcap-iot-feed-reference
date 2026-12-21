/*
 * testy.c - testy odbiornika C (uruchamiać z katalogu odbiornik-c: ./testy/testy).
 * Dane referencyjne: ../odbiornik/dane_testowe (złoty wektor CAP_ALERT, próbka alarm.soia.info).
 * Identyfikatory IOT-xx: instrukcja krajowa rozdz. 10; AUDIO-xx/FUN-xx: wymagania SS100 v0.2.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "cykl.h"
#include "czas.h"
#include "dziennik.h"
#include "json.h"
#include "konfiguracja.h"
#include "kryptografia.h"
#include "ocena.h"
#include "odbiornik.h"
#include "pakiet.h"
#include "podpis.h"
#include "stan.h"
#include "terc.h"
#include "wav.h"

#define DANE "../odbiornik/dane_testowe"
#define KLUCZ_ARCHIWALNY DANE "/plcap-iot-soia-2026-02.pem"

static int n_asercji, n_bledow;
static const char *biezacy_test;
#define SPRAWDZ(w)                                                                                   \
    do {                                                                                             \
        n_asercji++;                                                                                 \
        if (!(w)) {                                                                                  \
            n_bledow++;                                                                              \
            fprintf(stderr, "  BŁĄD [%s] %s:%d: %s\n", biezacy_test, __FILE__, __LINE__, #w);         \
        }                                                                                            \
    } while (0)
#define SPRAWDZ_TEKST(a, b)                                                                          \
    do {                                                                                             \
        const char *x_ = (a), *y_ = (b);                                                             \
        n_asercji++;                                                                                 \
        if (!x_ || !y_ || strcmp(x_, y_) != 0) {                                                     \
            n_bledow++;                                                                              \
            fprintf(stderr, "  BŁĄD [%s] %s:%d: '%s' != '%s'\n", biezacy_test, __FILE__, __LINE__,   \
                    x_ ? x_ : "(null)", y_ ? y_ : "(null)");                                         \
        }                                                                                            \
    } while (0)

static const int64_t T0 = 1794916800000000LL; /* 2026-11-17T12:00:00Z */
#define S(x) ((int64_t)(x) * US_NA_S)

/* ---- narzędzia ------------------------------------------------------------------------ */

static char *czytaj(const char *sciezka, size_t *dl) {
    FILE *f = fopen(sciezka, "rb");
    j_bufor b = {0};
    char k[65536];
    size_t n;
    if (!f) return NULL;
    while ((n = fread(k, 1, sizeof k, f)) > 0) j_bufor_dopisz(&b, k, n);
    fclose(f);
    if (!b.dane) j_bufor_dopisz(&b, "", 0);
    if (dl) *dl = b.dl;
    return b.dane;
}

static void zapisz(const char *sciezka, const void *d, size_t n) {
    FILE *f = fopen(sciezka, "wb");
    if (!f || fwrite(d, 1, n, f) != n) fprintf(stderr, "  zapis %s nieudany\n", sciezka);
    if (f) fclose(f);
}

static j_wartosc *wczytaj_json(const char *sciezka) {
    size_t dl;
    char *d = czytaj(sciezka, &dl);
    j_wartosc *w = d ? j_parsuj(d, dl, NULL, 0) : NULL;
    free(d);
    return w;
}

static char katalog[512];
static void nowy_katalog(void) {
    snprintf(katalog, sizeof katalog, "/tmp/odb-test-XXXXXX");
    if (!mkdtemp(katalog)) abort();
}
static void sciezka(char *wyj, size_t dl, const char *nazwa) {
    snprintf(wyj, dl, "%s/%s", katalog, nazwa);
}

/* ---- klucz testowy i budowa feedu ------------------------------------------------------ */

static EVP_PKEY *klucz_prywatny;
static char pem_publiczny[512];

static void generuj_klucz(void) {
    EVP_PKEY_CTX *c = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    EVP_PKEY_keygen_init(c);
    EVP_PKEY_keygen(c, &klucz_prywatny);
    EVP_PKEY_CTX_free(c);
    BIO *b = BIO_new(BIO_s_mem());
    PEM_write_bio_PUBKEY(b, klucz_prywatny);
    int n = BIO_read(b, pem_publiczny, sizeof pem_publiczny - 1);
    pem_publiczny[n > 0 ? n : 0] = '\0';
    BIO_free(b);
}

static void podpisz_kluczem(j_wartosc *feed, EVP_PKEY *k, const char *kid) {
    j_bufor b = {0};
    unsigned char sig[64];
    size_t dl = sizeof sig;
    char b64[100];
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    j_kanoniczny_bez(feed, "signature", &b);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    EVP_DigestSignInit(c, NULL, NULL, NULL, k);
    EVP_DigestSign(c, sig, &dl, (unsigned char *)b.dane, b.dl);
    EVP_MD_CTX_free(c);
    j_bufor_zwolnij(&b);
    size_t o = 0;
    for (size_t i = 0; i < 64; i += 3) {
        unsigned v = (unsigned)sig[i] << 16 | (i + 1 < 64 ? (unsigned)sig[i + 1] << 8 : 0) | (i + 2 < 64 ? sig[i + 2] : 0);
        b64[o++] = a[(v >> 18) & 63];
        b64[o++] = a[(v >> 12) & 63];
        if (i + 1 < 64) b64[o++] = a[(v >> 6) & 63];
        if (i + 2 < 64) b64[o++] = a[v & 63];
    }
    b64[o] = '\0';
    j_wartosc *p = j_nowy(J_OBIEKT), *sf = j_nowy(J_TABLICA);
    j_ustaw_tekst(p, "alg", "Ed25519");
    j_ustaw_tekst(p, "kid", kid);
    j_dodaj(sf, j_nowy_tekst("feed-without-signature"));
    j_ustaw(p, "signedFields", sf);
    j_ustaw_tekst(p, "value", b64);
    j_ustaw(feed, "signature", p);
}

typedef struct {
    const char *id;
    int64_t od;
    int okno_s;
    const char *terc, *typ, *sygnal, *cap_status, *stan, *klasa, *nazwa_geokodu, *zastepuje;
} opcje_komendy;

static j_wartosc *komenda(opcje_komendy o) {
    char t1[32], t2[32];
    j_wartosc *k = j_nowy(J_OBIEKT), *area = j_nowy(J_OBIEKT), *geo = j_nowy(J_TABLICA), *g = j_nowy(J_OBIEKT),
              *zast = j_nowy(J_TABLICA);
    const char *typ = o.typ ? o.typ : "START";
    czas_iso_formatuj(o.od ? o.od : T0, t1);
    czas_iso_formatuj((o.od ? o.od : T0) + S(o.okno_s ? o.okno_s : 180), t2);
    j_ustaw_tekst(k, "iotCommandId", o.id ? o.id : "iot-start-A");
    j_ustaw_tekst(k, "commandType", typ);
    j_ustaw_tekst(k, "targetDeviceClass", o.klasa ? o.klasa : "SIREN_CONTROLLER");
    j_ustaw_tekst(k, "signalCode", o.sygnal ? o.sygnal : strcmp(typ, "START") == 0 ? "SIREN_ALARM_MODULATED_3M" : "SIREN_CANCEL_PENDING");
    j_ustaw_tekst(k, "capIdentifier", "PL-CAP-TEST");
    j_ustaw_tekst(k, "capMsgType", strcmp(typ, "START") == 0 ? "Alert" : "Cancel");
    j_ustaw_tekst(k, "capStatus", o.cap_status ? o.cap_status : "Actual");
    j_ustaw(k, "capReferences", j_nowy(J_NULL));
    j_ustaw_tekst(k, "state", o.stan ? o.stan : "Published");
    j_ustaw(k, "commandSequence", j_nowa_liczba(1));
    if (o.zastepuje) j_dodaj(zast, j_nowy_tekst(o.zastepuje));
    j_ustaw(k, "replacesCommandIds", zast);
    if (!strcmp(typ, "ALL_CLEAR")) j_ustaw_tekst(k, "announcedCommandId", "iot-start-A");
    j_ustaw_tekst(g, "valueName", o.nazwa_geokodu ? o.nazwa_geokodu : "PL-TERYT:TERC-GMI");
    j_ustaw_tekst(g, "value", o.terc ? o.terc : "2061011");
    j_dodaj(geo, g);
    j_ustaw_tekst(area, "areaDesc", "obszar testowy");
    j_ustaw(area, "geocodes", geo);
    j_ustaw(k, "area", area);
    j_ustaw_tekst(k, "actionNotBefore", t1);
    j_ustaw_tekst(k, "actionNotAfter", t2);
    j_ustaw_tekst(k, "createdAt", t1);
    return k;
}

typedef struct {
    const char *srodowisko, *wersja_profilu, *wersja_slownika;
    long long sekwencja;
} opcje_feedu;

/* Feed jak na serwerze: generatedAt w kubełku 5 s, ważność 60 s, sequence = generatedAt [ms]. */
static j_wartosc *feed(int64_t teraz, j_wartosc **komendy, size_t n, opcje_feedu o) {
    char t1[32], t2[32];
    int64_t kubel = teraz / S(5) * S(5);
    j_wartosc *f = j_nowy(J_OBIEKT), *ak = j_nowy(J_TABLICA), *ew = j_nowy(J_TABLICA);
    czas_iso_formatuj(kubel, t1);
    czas_iso_formatuj(kubel + S(60), t2);
    j_ustaw_tekst(f, "profile", "PL-CAP-DIST-IOT");
    j_ustaw_tekst(f, "profileVersion", o.wersja_profilu ? o.wersja_profilu : "0.1");
    j_ustaw_tekst(f, "environment", o.srodowisko ? o.srodowisko : "demo");
    j_ustaw_tekst(f, "dictionaryVersion", o.wersja_slownika ? o.wersja_slownika : "2026.1");
    j_ustaw_tekst(f, "generatedAt", t1);
    j_ustaw(f, "sequence", j_nowa_liczba(o.sekwencja ? o.sekwencja : kubel / 1000));
    j_ustaw_tekst(f, "feedExpiresAt", t2);
    for (size_t i = 0; i < n; i++) j_dodaj(ak, komendy[i]);
    j_ustaw(f, "activeCommands", ak);
    j_ustaw(f, "eventWindow", ew);
    podpisz_kluczem(f, klucz_prywatny, "test-kid");
    return f;
}

/* ---- konfiguracja testowa -------------------------------------------------------------- */

static konf_t konf;

static void konfiguracja(const char *tryb, const char *terc, const char *wyjscie) {
    char p[600], pem[600], odcisk[65], tresc[4096], b[512];
    sciezka(pem, sizeof pem, "klucz.pem");
    zapisz(pem, pem_publiczny, strlen(pem_publiczny));
    kr_klucz *k = kr_klucz_z_pem(pem_publiczny, strlen(pem_publiczny), b, sizeof b);
    kr_odcisk(k, odcisk);
    kr_klucz_zwolnij(k);
    snprintf(tresc, sizeof tresc,
             "{\"serwer\":\"http://127.0.0.1:1\",\"dopusc_http_lokalny\":true,\"srodowisko\":\"demo\","
             "\"wersje_profilu\":[\"0.1\"],\"wersje_slownika\":[\"2026.1\"],\"klasa_urzadzenia\":\"SIREN_CONTROLLER\","
             "\"terc\":[\"%s\"],\"klucze\":[{\"kid\":\"test-kid\",\"plik_pem\":\"klucz.pem\",\"odcisk_sha256\":\"%s\"}],"
             "\"plik_stanu\":\"stan.json\",\"tryb\":\"%s\",\"okres_s\":30,\"timeout_s\":10%s%s}",
             terc, odcisk, tryb, wyjscie ? ",\"wyjscie\":" : "", wyjscie ? wyjscie : "");
    sciezka(p, sizeof p, "konfiguracja.json");
    zapisz(p, tresc, strlen(tresc));
    konf_zwolnij(&konf);
    if (konf_wczytaj(p, &konf, b, sizeof b)) fprintf(stderr, "  konfiguracja: %s\n", b);
}

/* ---- atrapy dla odbiornika ------------------------------------------------------------- */

static int64_t zegar_testowy;
static int64_t zegar(void *c) {
    (void)c;
    return zegar_testowy;
}
static double pol(void *c) {
    (void)c;
    return 0.5;
}

typedef struct {
    j_wartosc **(*plan)(int64_t teraz, size_t *n);
    int status;
    const char *typ;
    const char *retry_after;
    int64_t data_przesuniecie;
    char ostatni_inm[256];
    int zadan;
    int blad_sieci;
    const char *srodowisko;
} transport_t;

static int transport(void *ctx, const char *url, const char *inm, int timeout, http_odp_t *o, char *blad, size_t dlb) {
    transport_t *t = ctx;
    (void)url;
    (void)timeout;
    memset(o, 0, sizeof *o);
    t->zadan++;
    snprintf(t->ostatni_inm, sizeof t->ostatni_inm, "%s", inm ? inm : "");
    if (t->blad_sieci) {
        snprintf(blad, dlb, "timeout");
        return -1;
    }
    o->status = t->status ? t->status : 200;
    snprintf(o->content_type, sizeof o->content_type, "%s", t->typ ? t->typ : "application/json; charset=utf-8");
    if (t->retry_after) snprintf(o->retry_after, sizeof o->retry_after, "%s", t->retry_after);
    int64_t data = zegar_testowy + t->data_przesuniecie;
    time_t s = (time_t)(data / US_NA_S);
    struct tm tm;
    gmtime_r(&s, &tm);
    strftime(o->date, sizeof o->date, "%a, %d %b %Y %H:%M:%S GMT", &tm);
    if (o->status != 200) {
        o->cialo = calloc(1, 1);
        return 0;
    }
    size_t n = 0;
    j_wartosc **k = t->plan ? t->plan(zegar_testowy, &n) : NULL;
    j_wartosc *f = feed(zegar_testowy, k, n, (opcje_feedu){.srodowisko = t->srodowisko});
    free(k);
    j_bufor b = {0};
    j_kanoniczny(f, &b);
    long long seq = 0;
    j_calkowita(j_pole(f, "sequence"), &seq);
    snprintf(o->etag, sizeof o->etag, "\"%lld\"", seq);
    o->cialo = b.dane;
    o->dl = b.dl;
    j_zwolnij(f);
    return 0;
}

typedef struct {
    int zlecen;
    int blad;
    char decyzja_przed[64];
    int zajety;
} wykonawca_t;
static wykonawca_t wyk;

static int zlec_test(odbiornik_t *o, const char *id, const char *funkcja, int64_t najwczesniej, int64_t np, char *blad, size_t dlb) {
    (void)najwczesniej;
    (void)funkcja;
    (void)np;
    j_wartosc *s;
    int brak;
    char b[256];
    s = stan_wczytaj(o->konf->plik_stanu, &brak, b, sizeof b);
    snprintf(wyk.decyzja_przed, sizeof wyk.decyzja_przed, "%s", s && stan_decyzja(s, id) ? stan_decyzja(s, id) : "-");
    j_zwolnij(s);
    wyk.zlecen++;
    if (wyk.blad) {
        snprintf(blad, dlb, "przekaźnik nie odpowiada");
        return -1;
    }
    wyk.zajety = 1;
    return 0;
}
static int zajety_test(odbiornik_t *o) {
    (void)o;
    return wyk.zajety;
}

static transport_t tr;
static odbiornik_t odb;

static void przygotuj_odbiornik(const char *tryb) {
    char b[256], p[600];
    nowy_katalog();
    konfiguracja(tryb, "2061011", NULL);
    sciezka(p, sizeof p, "stan.json");
    j_wartosc *s = stan_nowy(T0);
    stan_zapisz(s, p, b, sizeof b);
    j_zwolnij(s);
    memset(&tr, 0, sizeof tr);
    memset(&wyk, 0, sizeof wyk);
    zegar_testowy = T0;
    odb_inicjuj(&odb, &konf, b, sizeof b);
    odb.transport = transport;
    odb.transport_ctx = &tr;
    odb.teraz = zegar;
    odb.losowosc = pol;
    odb.zlec_cykl = zlec_test;
    odb.tor_zajety = zajety_test;
    odb.gotowosc_alarm = 1;
}

static const char *decyzja(const char *id) {
    static char wynik[64];
    char b[256];
    int brak;
    j_wartosc *s = stan_wczytaj(konf.plik_stanu, &brak, b, sizeof b);
    snprintf(wynik, sizeof wynik, "%s", s && stan_decyzja(s, id) ? stan_decyzja(s, id) : "-");
    j_zwolnij(s);
    return wynik;
}

static j_wartosc **plan_start(int64_t t, size_t *n) {
    (void)t;
    j_wartosc **k = malloc(sizeof *k);
    k[0] = komenda((opcje_komendy){0});
    *n = 1;
    return k;
}
static j_wartosc **plan_przyszly_i_anulowanie(int64_t t, size_t *n) {
    j_wartosc **k = malloc(2 * sizeof *k);
    k[0] = komenda((opcje_komendy){.od = T0 + S(60)});
    *n = 1;
    if (t >= T0 + S(20)) {
        k[1] = komenda((opcje_komendy){.id = "iot-cancel-A", .typ = "CANCEL_PENDING", .od = T0 + S(20), .okno_s = 3600, .zastepuje = "iot-start-A"});
        *n = 2;
    }
    return k;
}
static j_wartosc **plan_przyszly(int64_t t, size_t *n) {
    (void)t;
    j_wartosc **k = malloc(sizeof *k);
    k[0] = komenda((opcje_komendy){.od = T0 + S(60)});
    *n = 1;
    return k;
}
static j_wartosc **plan_start_teraz(int64_t t, size_t *n) {
    j_wartosc **k = malloc(sizeof *k);
    static int64_t poczatek = 0;
    if (!poczatek || t - poczatek > S(170)) poczatek = t;
    k[0] = komenda((opcje_komendy){.od = poczatek});
    *n = 1;
    return k;
}
static j_wartosc **plan_dwa(int64_t t, size_t *n) {
    (void)t;
    j_wartosc **k = malloc(2 * sizeof *k);
    k[0] = komenda((opcje_komendy){0});
    k[1] = komenda((opcje_komendy){.id = "iot-start-B", .terc = "2061", .nazwa_geokodu = "PL-TERYT:TERC-POW"});
    *n = 2;
    return k;
}

/* ======================================================================================== */

static void test_json(void) {
    char bl[160];
    const char *zle[] = {"{\"a\":1.5}", "{\"a\":1e3}", "{\"a\":9007199254740993}", "{\"a\":1,\"a\":2}",
                         "\"\\ud800\"", "\"\\udc00\"", "\"\xC3\x28\"", "\"\xED\xA0\x80\"", "\"a\tb\"", "{} x",
                         "\xEF\xBB\xBF{}", "NaN", "[1,]", "{\"a\" 1}", "01", "", "{\"a\":tru}"};
    for (size_t i = 0; i < sizeof zle / sizeof *zle; i++) {
        j_wartosc *w = j_parsuj(zle[i], strlen(zle[i]), bl, sizeof bl);
        if (w) fprintf(stderr, "  przyjęto niepoprawny JSON #%zu\n", i);
        SPRAWDZ(w == NULL);
        j_zwolnij(w);
    }
    char gleboki[200];
    memset(gleboki, '[', 100);
    memset(gleboki + 100, ']', 100);
    SPRAWDZ(j_parsuj(gleboki, 200, bl, sizeof bl) == NULL);
    const char *we = "{ \"b\" : [ 1 , -0 , \"\\u0001\\u001f\\n\\\"\\/\" , \"\\ud83d\\ude80\" ], \"a\":null, \"A\":true }";
    j_wartosc *w = j_parsuj(we, strlen(we), bl, sizeof bl);
    j_bufor b = {0};
    SPRAWDZ(w && j_kanoniczny(w, &b) == 0);
    SPRAWDZ_TEKST(b.dane, "{\"A\":true,\"a\":null,\"b\":[1,0,\"\\u0001\\u001f\\n\\\"/\",\"\xF0\x9F\x9A\x80\"]}");
    j_bufor_zwolnij(&b);
    j_zwolnij(w);
}

static void test_kanoniczny_zgodny_z_python(void) {
    struct {
        const char *plik, *sha;
    } p[] = {{DANE "/iot-feed-ed25519-demo.signed.json", "0c2c1a6fbc3d8a687f772dd135d9a446e3af76300d609e1d361ad851d2bfe91f"},
             {DANE "/feed-alarm-soia-2026-11-17.json", "3f5757a551ecfae27d84e1edc9c826b00228fa2b24aaed08e0e046c670bfd6e5"}};
    for (int i = 0; i < 2; i++) {
        j_wartosc *f = wczytaj_json(p[i].plik);
        j_bufor b = {0};
        char sha[65];
        SPRAWDZ(f && j_kanoniczny_bez(f, "signature", &b) == 0);
        kr_sha256_hex(b.dane, b.dl, sha);
        SPRAWDZ_TEKST(sha, p[i].sha);
        j_bufor_zwolnij(&b);
        j_zwolnij(f);
    }
}

static void test_alarm_gov_pl(void) {
    const char *pliki[] = {DANE "/feed-0.1-alarm-gov-pl-2026-12-21.json", DANE "/feed-0.2-alarm-gov-pl-2026-12-21.json"};
    konf_t k;
    char blad[256];
    int wynik = konf_wczytaj("konfiguracja.przyklad.json", &k, blad, sizeof blad);
    SPRAWDZ(wynik == 0);
    if (wynik) return;
    for (int i = 0; i < 2; i++) {
        if (i) {
            strcpy(k.wersje_profilu[0], "0.2");
            strcpy(k.wersje_slownika[0], "2026.2");
        }
        j_wartosc *f = wczytaj_json(pliki[i]);
        int64_t teraz = 0, koniec = 0;
        SPRAWDZ(czas_iso_parsuj(j_tekst(j_pole(f, "generatedAt")), &teraz) == 0);
        SPRAWDZ(czas_iso_parsuj(j_tekst(j_pole(f, "feedExpiresAt")), &koniec) == 0);
        j_wartosc *stan = stan_nowy(teraz);
        ocena_t oc;
        SPRAWDZ(ocen_feed(f, stan, &k, teraz, &oc));
        SPRAWDZ(!oc.do_uruchomienia.n && j_pole(f, "eventWindow")->n_el == 8);
        ocena_zwolnij(&oc);
        SPRAWDZ(!ocen_feed(f, stan, &k, koniec, &oc));
        SPRAWDZ_TEKST(oc.powod, "feed_wygasl");
        ocena_zwolnij(&oc);
        j_ustaw(f, "eventWindow", j_nowy(J_TABLICA));
        SPRAWDZ(!ocen_feed(f, stan, &k, teraz, &oc));
        SPRAWDZ_TEKST(oc.powod, "podpis_niepoprawny");
        ocena_zwolnij(&oc);
        j_zwolnij(f);
        j_zwolnij(stan);
    }
    konf_zwolnij(&k);
}

static void test_podpis_iot_02(void) {
    char bl[160], powod[128], odcisk[65];
    size_t dl;
    char *pem = czytaj(DANE "/iot-feed-ed25519-demo.public.pem", &dl);
    kr_klucz *demo = kr_klucz_z_pem(pem, dl, bl, sizeof bl);
    free(pem);
    pem = czytaj(KLUCZ_ARCHIWALNY, &dl);
    kr_klucz *prod = kr_klucz_z_pem(pem, dl, bl, sizeof bl);
    free(pem);
    kr_odcisk(prod, odcisk);
    SPRAWDZ_TEKST(odcisk, "cbdba8255dcef3885912d6b711a56d57463ecbece9cc6af00e0381dd19a7e014");
    kr_wpis kd = {"iot-demo-2026", demo}, kp = {"plcap-iot-soia-2026-02", prod};
    j_wartosc *gv = wczytaj_json(DANE "/iot-feed-ed25519-demo.signed.json");
    j_wartosc *zywy = wczytaj_json(DANE "/feed-alarm-soia-2026-11-17.json");
    SPRAWDZ(podpis_sprawdz(gv, &kd, 1, powod, sizeof powod) == 1);
    SPRAWDZ(podpis_sprawdz(zywy, &kp, 1, powod, sizeof powod) == 1);
    SPRAWDZ(podpis_sprawdz(gv, &kp, 1, powod, sizeof powod) == 0);
    SPRAWDZ_TEKST(powod, "nieznany_kid:iot-demo-2026");
    /* zmiana podpisanych danych */
    j_wartosc *z = j_kopia(gv);
    j_wartosc *g = j_pole_m(j_pole_m(j_pole_m(j_pole_m(z, "activeCommands")->el[0], "area"), "geocodes")->el[0], "value");
    free(g->tekst);
    g->tekst = strdup("1465");
    g->dl = 4;
    SPRAWDZ(podpis_sprawdz(z, &kd, 1, powod, sizeof powod) == 0);
    SPRAWDZ_TEKST(powod, "podpis_niepoprawny");
    j_zwolnij(z);
    z = j_kopia(gv);
    j_ustaw(z, "sequence", j_nowa_liczba(1));
    SPRAWDZ(podpis_sprawdz(z, &kd, 1, powod, sizeof powod) == 0);
    j_zwolnij(z);
    struct {
        const char *pole, *wartosc, *oczekiwany;
    } p[] = {{"alg", "none", "niedozwolony_algorytm"}, {"value", "!!!", "zly_format_podpisu"}, {"value", "AAAA", "zly_format_podpisu"}};
    for (int i = 0; i < 3; i++) {
        z = j_kopia(gv);
        j_ustaw_tekst(j_pole_m(z, "signature"), p[i].pole, p[i].wartosc);
        SPRAWDZ(podpis_sprawdz(z, &kd, 1, powod, sizeof powod) == 0);
        SPRAWDZ_TEKST(powod, p[i].oczekiwany);
        j_zwolnij(z);
    }
    z = j_kopia(gv);
    j_wartosc *sf = j_nowy(J_TABLICA);
    j_dodaj(sf, j_nowy_tekst("activeCommands"));
    j_ustaw(j_pole_m(z, "signature"), "signedFields", sf);
    SPRAWDZ(podpis_sprawdz(z, &kd, 1, powod, sizeof powod) == 0);
    SPRAWDZ_TEKST(powod, "niedozwolony_zakres_podpisu");
    j_usun(z, "signature");
    SPRAWDZ(podpis_sprawdz(z, &kd, 1, powod, sizeof powod) == 0);
    SPRAWDZ_TEKST(powod, "brak_podpisu");
    j_zwolnij(z);
    j_zwolnij(gv);
    j_zwolnij(zywy);
    kr_klucz_zwolnij(demo);
    kr_klucz_zwolnij(prod);
    SPRAWDZ(kr_klucz_z_pem("x", 1, bl, sizeof bl) == NULL);
}

static void test_terc_iot_04(void) {
    struct {
        const char *a, *u;
        int w;
    } t[] = {{"1008021", "1008021", 1}, {"1008", "1008021", 1}, {"10", "1008021", 1}, {"PL", "1008021", 1},
             {"pl", "1008021", 1},      {"1008022", "1008021", 0}, {"1008032", "1008021", 0}, {"1465", "1008021", 0},
             {"1008023", "1008024", 1}, {"1008023", "1008025", 1}, {"1008024", "1008024", 1}, {"1008025", "1008024", 0},
             {"1008024", "1008025", 0}, {"1008024", "1008023", 0}, {"100802", "1008021", 0}, {"1008021", "1008", 0},
             {"2061011", "2061011", 1}, {"2061", "2061011", 1},    {"20", "2061011", 1},      {"2002", "2061011", 0},
             {"\xEF\xBC\x91\xEF\xBC\x90", "1008021", 0}, {"10 08", "1008021", 0}, {"", "1008021", 0},
             {NULL, "1008021", 0}, {"10080211", "1008021", 0}, {"PL", "PL", 1}, {"10", "PL", 0}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        int w = terc_obszar_obejmuje(t[i].a, t[i].u);
        if (w != t[i].w) fprintf(stderr, "  TERC %s -> %s: %d\n", t[i].a ? t[i].a : "NULL", t[i].u, w);
        SPRAWDZ(w == t[i].w);
    }
    SPRAWDZ(terc_nazwa_geokodu("PL-TERYT:TERC-GMI") && terc_nazwa_geokodu("TERYT"));
    SPRAWDZ(!terc_nazwa_geokodu("PL-TERYT:SIMC") && !terc_nazwa_geokodu("PL-TERYT:ULIC") && !terc_nazwa_geokodu("PL-TERYT:powiat"));
    SPRAWDZ(terc_kod_urzadzenia("2061011") && !terc_kod_urzadzenia("206101") && !terc_kod_urzadzenia("PL") &&
            !terc_kod_urzadzenia(" 2061011"));
}

static void test_czas(void) {
    int64_t t;
    char f[32];
    SPRAWDZ(czas_iso_parsuj("2026-11-17T12:00:00.000Z", &t) == 0 && t == T0);
    SPRAWDZ(czas_iso_parsuj("2026-11-17T13:00:00+01:00", &t) == 0 && t == T0);
    SPRAWDZ(czas_iso_parsuj("2026-11-17T12:00:00.5Z", &t) == 0 && t == T0 + 500000);
    SPRAWDZ(czas_iso_parsuj("2026-11-17T12:00:00.123456Z", &t) == 0 && t == T0 + 123456);
    const char *zle[] = {"2026-02-30T00:00:00Z", "2026-11-17T24:00:00Z", "2026-11-17T12:00:00", "2026-11-17 12:00:00Z",
                         "2026-11-17T12:00:00.1234567Z", "2026-11-17T12:00:00.Z", "2026-11-17T12:00:00Zx", ""};
    for (size_t i = 0; i < sizeof zle / sizeof *zle; i++) SPRAWDZ(czas_iso_parsuj(zle[i], &t) != 0);
    czas_iso_formatuj(T0 + 123456, f);
    SPRAWDZ_TEKST(f, "2026-11-17T12:00:00.123Z");
    czas_iso_formatuj(951782400LL * US_NA_S, f);
    SPRAWDZ_TEKST(f, "2000-02-29T00:00:00.000Z");
    SPRAWDZ(czas_http_parsuj("Tue, 17 Nov 2026 12:00:00 GMT", &t) == 0 && t == T0);
    SPRAWDZ(czas_http_parsuj("Tue, 17 Nov 2026 12:00:00", &t) != 0);
    SPRAWDZ(czas_data_parsuj("2026-11-17", &t) == 0 && t == T0 - S(12 * 3600));
}

static void test_ocena(void) {
    ocena_t o;
    j_wartosc *s = stan_nowy(T0), *f;
    j_wartosc *k[2];
    nowy_katalog();
    konfiguracja("wykonanie", "2061011", NULL);
#define OCEN(feed_, teraz_) (ocena_zwolnij(&o), ocen_feed((feed_), s, &konf, (teraz_), &o))
    memset(&o, 0, sizeof o);
    f = feed(T0, NULL, 0, (opcje_feedu){.srodowisko = "production"});
    OCEN(f, T0);
    SPRAWDZ_TEKST(o.powod, "inne_srodowisko:production");
    j_zwolnij(f);
    f = feed(T0, NULL, 0, (opcje_feedu){.wersja_profilu = "0.2"});
    OCEN(f, T0);
    SPRAWDZ_TEKST(o.powod, "nieobslugiwana_wersja_profilu:0.2");
    j_zwolnij(f);
    f = feed(T0, NULL, 0, (opcje_feedu){0});
    OCEN(f, T0 + S(60)); /* = feedExpiresAt */
    SPRAWDZ_TEKST(o.powod, "feed_wygasl");
    OCEN(f, T0 + S(60) - 1);
    SPRAWDZ(o.przyjety);
    OCEN(f, T0 - S(300));
    SPRAWDZ_TEKST(o.powod, "feed_z_przyszlosci_sprawdz_zegar");
    j_ustaw(s, "ostatnia_sekwencja", j_nowa_liczba(T0 / 1000));
    OCEN(f, T0);
    SPRAWDZ_TEKST(o.powod, "kopia_bez_zmian");
    j_ustaw(s, "ostatnia_sekwencja", j_nowa_liczba(T0 / 1000 + 1));
    OCEN(f, T0);
    SPRAWDZ_TEKST(o.powod, "sekwencja_starsza_niz_zapisana");
    j_ustaw(s, "ostatnia_sekwencja", j_nowa_liczba(0));
    j_zwolnij(f);
    /* okno IOT-07: granica włącznie */
    k[0] = komenda((opcje_komendy){0});
    f = feed(T0 + S(180), k, 1, (opcje_feedu){0});
    OCEN(f, T0 + S(180));
    SPRAWDZ(o.do_uruchomienia.n == 1);
    OCEN(f, T0 + S(180) + 1);
    SPRAWDZ(o.do_uruchomienia.n == 0 && o.po_oknie.n == 1);
    j_zwolnij(f);
    k[0] = komenda((opcje_komendy){.od = T0 + S(60)});
    f = feed(T0, k, 1, (opcje_feedu){0});
    OCEN(f, T0);
    SPRAWDZ(o.oczekujace.n == 1 && o.do_uruchomienia.n == 0);
    j_zwolnij(f);
    /* kwalifikacja */
    struct {
        opcje_komendy op;
        const char *powod;
    } p[] = {{{.cap_status = "Exercise"}, "capStatus:Exercise"}, {{.stan = "Cancelled"}, "state:Cancelled"},
             {{.klasa = "DISPLAY"}, "inna_klasa:DISPLAY"}, {{.sygnal = "SIREN_CANCEL_PENDING"}, "nieznana_para:START/SIREN_CANCEL_PENDING"},
             {{.sygnal = "SIREN_ALL_CLEAR_CONTINUOUS_3M"}, "nieznana_para:START/SIREN_ALL_CLEAR_CONTINUOUS_3M"},
             {{.terc = "1465011"}, "poza_obszarem"}, {{.nazwa_geokodu = "PL-TERYT:SIMC"}, "poza_obszarem"}};
    for (size_t i = 0; i < sizeof p / sizeof *p; i++) {
        k[0] = komenda(p[i].op);
        f = feed(T0, k, 1, (opcje_feedu){0});
        OCEN(f, T0);
        SPRAWDZ(o.przyjety && o.do_uruchomienia.n == 0 && o.pominiete_powod.n == 1);
        if (o.pominiete_powod.n) SPRAWDZ_TEKST(o.pominiete_powod.el[0], p[i].powod);
        j_zwolnij(f);
    }
    /* anulowanie w tej samej kopii (po starcie na liście) */
    k[0] = komenda((opcje_komendy){0});
    k[1] = komenda((opcje_komendy){.id = "iot-cancel-A", .typ = "CANCEL_PENDING", .okno_s = 3600, .zastepuje = "iot-start-A"});
    f = feed(T0, k, 2, (opcje_feedu){0});
    OCEN(f, T0);
    SPRAWDZ(o.do_uruchomienia.n == 0 && o.anulowane.n == 1 && o.przetworzone_anulowania.n == 1);
    j_zwolnij(f);
    /* anulowanie nieznanego startu: no-op */
    k[0] = komenda((opcje_komendy){.id = "iot-cancel-A", .typ = "CANCEL_PENDING", .okno_s = 3600, .zastepuje = "iot-start-X"});
    f = feed(T0, k, 1, (opcje_feedu){0});
    OCEN(f, T0);
    SPRAWDZ(o.anulowane.n == 0 && o.przetworzone_anulowania.n == 1);
    j_zwolnij(f);
    /* obsłużona komenda: bez śladu */
    j_ustaw(stan_sekcja(s, "komendy"), "iot-start-A", stan_nowy_rekord("uruchomiono", T0, T0 + S(100)));
    k[0] = komenda((opcje_komendy){0});
    f = feed(T0, k, 1, (opcje_feedu){0});
    OCEN(f, T0);
    SPRAWDZ(o.do_uruchomienia.n == 0 && o.pominiete_id.n == 0);
    j_zwolnij(f);
    ocena_zwolnij(&o);
    j_zwolnij(s);
#undef OCEN
}

static void test_odbiornik_start_raz_iot_08(void) {
    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_start;
    for (int i = 0; i < 4; i++) {
        SPRAWDZ(odb_jeden_cykl(&odb) == 30.0);
        zegar_testowy += S(10);
    }
    SPRAWDZ(wyk.zlecen == 1);
    SPRAWDZ_TEKST(wyk.decyzja_przed, "w_trakcie"); /* decyzja trwale zapisana przed zleceniem */
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "zlecono");
    odb_zwolnij(&odb);
}

static void test_odbiornik_wyniki_i_restart(void) {
    char p[600], b[256];
    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_start;
    odb_jeden_cykl(&odb);
    /* wynik nadzorcy jak z procesu potomnego */
    cykl_wynik w;
    memset(&w, 0, sizeof w);
    snprintf(w.wynik, sizeof w.wynik, "wykonany_w_calosci");
    snprintf(w.przyczyna, sizeof w.przyczyna, "-");
    w.audio_start_us = T0;
    cykl_zlecenie z = {&konf, "iot-start-A", "ALARM", 0, 0, 0, 0};
    SPRAWDZ(cykl_zapisz_wynik(konf.katalog_roboczy, &z, &w) == 0);
    odb_odbierz_wyniki(&odb);
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "wykonany_w_calosci");
    cykl_nazwa_wyniku(&konf, "iot-start-A", p, sizeof p);
    SPRAWDZ(access(p, F_OK) != 0);
    odb_zwolnij(&odb);
    /* restart przy zleconym cyklu bez wyniku i wolnym torze: wynik nieznany, bez ponownej emisji */
    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_start;
    odb_jeden_cykl(&odb);
    odb_zwolnij(&odb);
    wyk.zajety = 0;
    odb_inicjuj(&odb, &konf, b, sizeof b);
    odb.transport = transport;
    odb.transport_ctx = &tr;
    odb.teraz = zegar;
    odb.losowosc = pol;
    odb.zlec_cykl = zlec_test;
    odb.tor_zajety = zajety_test;
    odb_przygotuj(&odb);
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "wynik_nieznany");
    zegar_testowy += S(10);
    wyk.zlecen = 0;
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 0);
    odb_zwolnij(&odb);
}

static void test_odbiornik_obserwacja_i_bledy(void) {
    char b[256];
    int brak;
    przygotuj_odbiornik("obserwacja");
    tr.plan = plan_start;
    odb_jeden_cykl(&odb);
    zegar_testowy += S(10);
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 0);
    j_wartosc *s = stan_wczytaj(konf.plik_stanu, &brak, b, sizeof b);
    SPRAWDZ(stan_rekord(s, "obserwacje", "iot-start-A") && !stan_rekord(s, "komendy", "iot-start-A"));
    j_zwolnij(s);
    odb_zwolnij(&odb);

    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_start;
    wyk.blad = 1;
    odb_jeden_cykl(&odb);
    zegar_testowy += S(10);
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 1);
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "blad_sterowania");
    odb_zwolnij(&odb);

    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_dwa;
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 1);
    SPRAWDZ_TEKST(decyzja("iot-start-B"), "zbieg_z_aktywnym_sygnalem");
    odb_zwolnij(&odb);

    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_przyszly;
    odb_jeden_cykl(&odb);
    s = stan_wczytaj(konf.plik_stanu, &brak, b, sizeof b);
    SPRAWDZ(stan_rekord(s, "oczekujace", "iot-start-A") != NULL);
    j_zwolnij(s);
    zegar_testowy += S(60);
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 1);
    odb_zwolnij(&odb);

    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_przyszly_i_anulowanie;
    for (int d = 0; d < 4; d++) {
        odb_jeden_cykl(&odb);
        zegar_testowy += S(20);
    }
    SPRAWDZ(wyk.zlecen == 0);
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "anulowana");
    odb_zwolnij(&odb);

    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_start;
    zegar_testowy += S(300);
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 0);
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "po_oknie");
    odb_zwolnij(&odb);
}

static void test_odbiornik_http_iot_06(void) {
    char b[256];
    int brak;
    przygotuj_odbiornik("wykonanie");
    odb_jeden_cykl(&odb);
    j_wartosc *s = stan_wczytaj(konf.plik_stanu, &brak, b, sizeof b);
    char etag[64];
    snprintf(etag, sizeof etag, "%s", stan_tekst(s, "ostatni_etag"));
    j_zwolnij(s);
    zegar_testowy += S(30);
    odb_jeden_cykl(&odb);
    SPRAWDZ_TEKST(tr.ostatni_inm, etag);
    size_t dl1, dl2;
    char *przed = czytaj(konf.plik_stanu, &dl1);
    tr.status = 304;
    SPRAWDZ(odb_jeden_cykl(&odb) == 30.0);
    SPRAWDZ(odb.odczyt_ok);
    char *po = czytaj(konf.plik_stanu, &dl2);
    SPRAWDZ(dl1 == dl2 && memcmp(przed, po, dl1) == 0); /* 304 nie przedłuża ważności */
    free(przed);
    free(po);
    zegar_testowy += S(120);
    odb_jeden_cykl(&odb);
    SPRAWDZ_TEKST(tr.ostatni_inm, ""); /* wygasła kopia: bez If-None-Match */
    SPRAWDZ(!odb.odczyt_ok); /* 304 po bezwarunkowym GET nie potwierdza odczytu */
    tr.status = 200;
    odb_jeden_cykl(&odb);
    SPRAWDZ(odb.odczyt_ok); /* udany odczyt zeruje serię błędów przed próbą 429/503 */
    tr.status = 429;
    tr.retry_after = "120";
    SPRAWDZ(odb_jeden_cykl(&odb) == 120.0);
    tr.retry_after = NULL;
    tr.status = 503;
    SPRAWDZ(odb_jeden_cykl(&odb) == 30.0);
    tr.status = 0;
    tr.blad_sieci = 1;
    SPRAWDZ(odb_jeden_cykl(&odb) == 60.0);
    tr.blad_sieci = 0;
    tr.status = 500;
    SPRAWDZ(odb_jeden_cykl(&odb) == 120.0);
    SPRAWDZ(odb_jeden_cykl(&odb) == 120.0);
    long long seq_przed = stan_sekwencja(odb.stan);
    tr.status = 200;
    tr.typ = "text/html";
    odb_jeden_cykl(&odb);
    tr.typ = NULL;
    tr.status = 406;
    odb_jeden_cykl(&odb);
    tr.status = 302;
    odb_jeden_cykl(&odb);
    tr.status = 200;
    tr.data_przesuniecie = S(300); /* zegar niewiarygodny */
    tr.plan = plan_start;
    zegar_testowy += S(30);
    odb_jeden_cykl(&odb);
    tr.data_przesuniecie = 0;
    tr.srodowisko = "production"; /* odrzucony feed nie zmienia ETag ani sekwencji */
    odb_jeden_cykl(&odb);
    SPRAWDZ(stan_sekwencja(odb.stan) == seq_przed && wyk.zlecen == 0);
    odb_zwolnij(&odb);
}

static void test_retencja_iot_09(void) {
    przygotuj_odbiornik("wykonanie");
    tr.plan = plan_start;
    odb_jeden_cykl(&odb);
    long long seq = stan_sekwencja(odb.stan);
    tr.plan = NULL;
    wyk.zajety = 0;
    zegar_testowy += S(26 * 3600);
    odb_jeden_cykl(&odb);
    SPRAWDZ(j_pole(odb.stan, "komendy")->n_par == 0 && stan_sekwencja(odb.stan) > seq);
    odb_zwolnij(&odb);
    char b[256];
    int brak;
    nowy_katalog();
    konfiguracja("wykonanie", "2061011", NULL);
    SPRAWDZ(stan_wczytaj(konf.plik_stanu, &brak, b, sizeof b) == NULL && brak == 1);
    zapisz(konf.plik_stanu, "{uszkodzony", 11);
    SPRAWDZ(stan_wczytaj(konf.plik_stanu, &brak, b, sizeof b) == NULL && brak == 0);
}

static void test_konfiguracja(void) {
    char p[600], b[512], odcisk[65], tresc[2048];
    konf_t k;
    nowy_katalog();
    konfiguracja("obserwacja", "2061011", NULL);
    SPRAWDZ(konf.n_terc == 1 && !konf.wykonanie && strcmp(konf.wyjscie_typ, "symulacja") == 0);
    kr_klucz *kk = kr_klucz_z_pem(pem_publiczny, strlen(pem_publiczny), b, sizeof b);
    kr_odcisk(kk, odcisk);
    kr_klucz_zwolnij(kk);
    struct {
        const char *pole, *wartosc, *oczekiwany;
    } p_[] = {{"terc", "[\"206101\"]", "nie jest kodem TERC"}, {"terc", "[\"PL\"]", "nie jest kodem TERC"},
              {"serwer", "\"http://alarm.gov.pl\"", "https://"}, {"tryby", "1", "nieznane pole"},
              {"okres_s", "300", "okres_s"}, {"okres_s", "30.5", "niecałkowita"},
              {"wyjscie", "{\"typ\":\"polecenie\"}", "wyjscie.typ"},
              {"wyjscie", "{\"typ\":\"audio\",\"pakiet\":\"m.json\",\"audio\":{\"backend\":\"oss\",\"urzadzenie\":\"x\"},\"ptt\":{\"typ\":\"brak\"}}", "backend"},
              {"wyjscie", "{\"typ\":\"audio\",\"pakiet\":\"m.json\",\"audio\":{\"backend\":\"alsa\",\"urzadzenie\":\"x\"},\"ptt\":{\"typ\":\"polecenie\",\"wlacz\":\"sh -c x\"}}", "wyjscie.ptt.wlacz"}};
    const char *baza = "{\"serwer\":\"https://alarm.gov.pl\",\"srodowisko\":\"production\",\"wersje_profilu\":[\"0.1\"],"
                       "\"wersje_slownika\":[\"2026.1\"],\"klasa_urzadzenia\":\"SIREN_CONTROLLER\",\"terc\":[\"2061011\"],"
                       "\"klucze\":[{\"kid\":\"k\",\"plik_pem\":\"klucz.pem\",\"odcisk_sha256\":\"%s\"}],\"plik_stanu\":\"s.json\"}";
    for (size_t i = 0; i < sizeof p_ / sizeof *p_; i++) {
        char bazowa[1024], wpis[600];
        snprintf(bazowa, sizeof bazowa, baza, odcisk);
        j_wartosc *d = j_parsuj(bazowa, strlen(bazowa), NULL, 0);
        j_usun(d, p_[i].pole);
        j_bufor bb = {0};
        j_kanoniczny(d, &bb);
        bb.dane[bb.dl - 1] = '\0'; /* bez zamykającego nawiasu */
        snprintf(wpis, sizeof wpis, ",\"%s\":%s}", p_[i].pole, p_[i].wartosc);
        snprintf(tresc, sizeof tresc, "%s%s", bb.dane, wpis);
        j_bufor_zwolnij(&bb);
        j_zwolnij(d);
        sciezka(p, sizeof p, "k.json");
        zapisz(p, tresc, strlen(tresc));
        int w = konf_wczytaj(p, &k, b, sizeof b);
        if (w == 0) konf_zwolnij(&k);
        SPRAWDZ(w != 0 && strstr(b, p_[i].oczekiwany) != NULL);
        if (w == 0 || !strstr(b, p_[i].oczekiwany)) fprintf(stderr, "  przypadek %zu: %s\n", i, b);
    }
    snprintf(tresc, sizeof tresc,
             "{\"serwer\":\"https://alarm.gov.pl\",\"srodowisko\":\"production\",\"wersje_profilu\":[\"0.1\"],"
             "\"wersje_slownika\":[\"2026.1\"],\"klasa_urzadzenia\":\"SIREN_CONTROLLER\",\"terc\":[\"2061011\"],"
             "\"klucze\":[{\"kid\":\"k\",\"plik_pem\":\"klucz.pem\",\"odcisk_sha256\":\"%064d\"}],\"plik_stanu\":\"s.json\"}", 0);
    zapisz(p, tresc, strlen(tresc));
    SPRAWDZ(konf_wczytaj(p, &k, b, sizeof b) != 0 && strstr(b, "podmiana"));
    konf_t przyklad;
    SPRAWDZ(konf_wczytaj("konfiguracja.przyklad.json", &przyklad, b, sizeof b) == 0);
    if (!b[0]) {
        SPRAWDZ_TEKST(przyklad.klucze[0].odcisk, "60d70f1010bb4301a029c67db1e96d89772fff7d6c0a9464c6070dc2d0faa8eb");
        SPRAWDZ_TEKST(przyklad.serwer, "https://alarm.gov.pl");
        SPRAWDZ_TEKST(przyklad.klucze[0].kid, "plcap-iot-gov-2026-01");
        SPRAWDZ_TEKST(przyklad.srodowisko, "production");
        SPRAWDZ_TEKST(przyklad.wyjscie_typ, "symulacja");
        SPRAWDZ(!przyklad.wykonanie && !konf_v02(&przyklad));
        konf_zwolnij(&przyklad);
    } else {
        fprintf(stderr, "  przykład: %s\n", b);
    }
}

/* ---- WAV i pakiet ----------------------------------------------------------------------- */

static void naglowek_wav(j_bufor *b, int format, int kanaly, int fs, int bity, size_t bajty_danych) {
    unsigned char h[44];
    unsigned blok = (unsigned)(kanaly * bity / 8);
    memcpy(h, "RIFF", 4);
    unsigned rozmiar = (unsigned)(36 + bajty_danych);
    for (int i = 0; i < 4; i++) h[4 + i] = (unsigned char)(rozmiar >> (8 * i));
    memcpy(h + 8, "WAVEfmt ", 8);
    h[16] = 16; h[17] = h[18] = h[19] = 0;
    h[20] = (unsigned char)format; h[21] = 0;
    h[22] = (unsigned char)kanaly; h[23] = 0;
    for (int i = 0; i < 4; i++) h[24 + i] = (unsigned char)((unsigned)fs >> (8 * i));
    unsigned br = (unsigned)fs * blok;
    for (int i = 0; i < 4; i++) h[28 + i] = (unsigned char)(br >> (8 * i));
    h[32] = (unsigned char)blok; h[33] = 0;
    h[34] = (unsigned char)bity; h[35] = 0;
    memcpy(h + 36, "data", 4);
    for (int i = 0; i < 4; i++) h[40 + i] = (unsigned char)(bajty_danych >> (8 * i));
    j_bufor_dopisz(b, h, 44);
}

/* Syntetyczny sygnał: modulowany (sweep 350-900 Hz, okres 5 s) albo ciągły 600 Hz. */
static double sygnal(double t, int modulowany) {
    static double faza = 0;
    double f = modulowany ? 625 + 275 * sin(2 * M_PI * t / 5.0 - M_PI / 2) : 600;
    if (t == 0) faza = 0;
    faza += 2 * M_PI * f / 8000.0;
    return 0.8 * sin(faza);
}

static void zrob_wav(const char *plik, double czas_s, int float32_stereo, int modulowany) {
    j_bufor b = {0};
    size_t n = (size_t)(czas_s * 8000);
    int kanaly = float32_stereo ? 2 : 1, bity = float32_stereo ? 32 : 16;
    naglowek_wav(&b, float32_stereo ? 3 : 1, kanaly, 8000, bity, n * (size_t)kanaly * (size_t)bity / 8);
    for (size_t i = 0; i < n; i++) {
        double v = sygnal((double)i / 8000, modulowany);
        for (int k = 0; k < kanaly; k++) {
            if (float32_stereo) {
                float f = (float)v;
                unsigned char x[4];
                memcpy(x, &f, 4);
                j_bufor_dopisz(&b, x, 4);
            } else {
                int16_t s = (int16_t)lrint(v * 32767);
                unsigned char x[2] = {(unsigned char)(s & 0xFF), (unsigned char)(((uint16_t)s >> 8) & 0xFF)};
                j_bufor_dopisz(&b, x, 2);
            }
        }
    }
    zapisz(plik, b.dane, b.dl);
    j_bufor_zwolnij(&b);
}

static void test_wav(void) {
    char p[600], bl[160];
    size_t dl;
    wav_info w;
    wav_analiza a;
    nowy_katalog();
    sciezka(p, sizeof p, "mod.wav");
    zrob_wav(p, 30, 1, 1);
    char *d = czytaj(p, &dl);
    SPRAWDZ(wav_parsuj((unsigned char *)d, dl, &w, bl, sizeof bl) == 0);
    SPRAWDZ_TEKST(w.format, "float32");
    SPRAWDZ(w.kanaly == 2 && w.fs == 8000 && w.ramek == 240000);
    SPRAWDZ(wav_analizuj(&w, &a) == 0);
    SPRAWDZ(a.modulowany && fabs(a.okres_modulacji_s - 5.0) < 0.3 && a.f_min_hz < 420 && a.f_max_hz > 850 && a.kanaly_zgodne);
    size_t n;
    int16_t *m = wav_do_s16_mono(&w, 1.0, &n);
    SPRAWDZ(m && n == 240000);
    double maks = 0;
    for (size_t i = 0; m && i < n; i++) {
        double r = fabs(m[i] / 32768.0 - wav_probka(&w, i, 0));
        if (r > maks) maks = r;
    }
    SPRAWDZ(maks < 2.0 / 32768);
    free(m);
    free(d);
    sciezka(p, sizeof p, "ciagly.wav");
    zrob_wav(p, 10, 0, 0);
    d = czytaj(p, &dl);
    SPRAWDZ(wav_parsuj((unsigned char *)d, dl, &w, bl, sizeof bl) == 0 && strcmp(w.format, "pcm16") == 0);
    SPRAWDZ(wav_analizuj(&w, &a) == 0 && !a.modulowany && fabs(a.f_mediana_hz - 600) < 5);
    /* uszkodzenia: nagłówek, długość danych, format */
    d[0] = 'X';
    SPRAWDZ(wav_parsuj((unsigned char *)d, dl, &w, bl, sizeof bl) != 0);
    d[0] = 'R';
    SPRAWDZ(wav_parsuj((unsigned char *)d, dl - 1, &w, bl, sizeof bl) != 0);
    d[20] = 2; /* ADPCM */
    SPRAWDZ(wav_parsuj((unsigned char *)d, dl, &w, bl, sizeof bl) != 0);
    free(d);
}

static const char *manifest_testowy(const char *wav, const char *funkcja, long long czas_ms) {
    static char m[600];
    char p[600], sha[65], tresc[1024];
    size_t dl;
    sciezka(p, sizeof p, wav);
    char *d = czytaj(p, &dl);
    kr_sha256_hex(d, dl, sha);
    free(d);
    snprintf(tresc, sizeof tresc,
             "{\"wersja\":\"test-1\",\"funkcje\":{\"%s\":{\"plik\":\"%s\",\"sha256\":\"%s\",\"rozmiar\":%zu,"
             "\"format\":\"pcm16\",\"fs\":8000,\"kanaly\":1,\"czas_ms\":%lld}}}",
             funkcja, wav, sha, dl, czas_ms);
    sciezka(m, sizeof m, "manifest.json");
    zapisz(m, tresc, strlen(tresc));
    return m;
}

static void test_pakiet_audio_04(void) {
    char p[600], prz[320], b[256];
    pakiet_t pk;
    pakiet_plik pp;
    nowy_katalog();
    sciezka(p, sizeof p, "alarm.wav");
    zrob_wav(p, 2, 0, 1);
    const char *m = manifest_testowy("alarm.wav", "ALARM", 2000);
    SPRAWDZ(pakiet_wczytaj(m, &pk, b, sizeof b) == 0);
    SPRAWDZ(pakiet_sprawdz(&pk, "ALARM", 0, &pp, prz, sizeof prz) == 0);
    pakiet_plik_zwolnij(&pp);
    SPRAWDZ(pakiet_sprawdz(&pk, "ALARM", 1, &pp, prz, sizeof prz) != 0 && strstr(prz, "czas_niezgodny"));
    SPRAWDZ(pakiet_sprawdz(&pk, "ODWOLANIE", 0, &pp, prz, sizeof prz) != 0 && strstr(prz, "brak_funkcji"));
    size_t dl;
    char *d = czytaj(p, &dl);
    d[100] ^= 1; /* jeden bit */
    zapisz(p, d, dl);
    SPRAWDZ(pakiet_sprawdz(&pk, "ALARM", 0, &pp, prz, sizeof prz) != 0 && strstr(prz, "suma_niezgodna"));
    zapisz(p, d, dl - 2);
    SPRAWDZ(pakiet_sprawdz(&pk, "ALARM", 0, &pp, prz, sizeof prz) != 0 && strstr(prz, "rozmiar_niezgodny"));
    unlink(p);
    SPRAWDZ(pakiet_sprawdz(&pk, "ALARM", 0, &pp, prz, sizeof prz) != 0 && strstr(prz, "brak_pliku"));
    free(d);
    /* ścieżka w manifeście: odrzucona (AUDIO-03) */
    const char *zly = "{\"wersja\":\"x\",\"funkcje\":{\"ALARM\":{\"plik\":\"../../etc/passwd\",\"sha256\":"
                      "\"0000000000000000000000000000000000000000000000000000000000000000\",\"rozmiar\":1,"
                      "\"format\":\"pcm16\",\"fs\":8000,\"kanaly\":1,\"czas_ms\":1}}}";
    sciezka(p, sizeof p, "zly.json");
    zapisz(p, zly, strlen(zly));
    SPRAWDZ(pakiet_wczytaj(p, &pk, b, sizeof b) != 0);
}

/* ---- cykl: prawdziwe procesy nadzorcy i odtwarzacza ---------------------------------------- */

static void konfiguracja_audio(const char *wyjscie_audio, int tpre, int tpost) {
    char wyj[2048], log[600], m[600];
    sciezka(log, sizeof log, "ptt.log");
    sciezka(m, sizeof m, "manifest.json");
    snprintf(wyj, sizeof wyj,
             "{\"typ\":\"audio\",\"pakiet\":\"%s\",\"audio\":%s,"
             "\"ptt\":{\"typ\":\"polecenie\",\"wlacz\":[\"/bin/sh\",\"-c\",\"echo ON $IOT_COMMAND_ID $IOT_FUNKCJA >> %s\"],"
             "\"wylacz\":[\"/bin/sh\",\"-c\",\"echo OFF $IOT_COMMAND_ID >> %s\"],\"timeout_s\":5},"
             "\"tpre_ms\":%d,\"tpost_ms\":%d,\"tolerancja_ms\":1000}",
             m, wyjscie_audio, log, log, tpre, tpost);
    konfiguracja("wykonanie", "2061011", wyj);
}

static void test_cykl_pelny_audio_08(void) {
    char p[600], wyj_audio[800], wy[700];
    cykl_wynik w;
    nowy_katalog();
    sciezka(p, sizeof p, "alarm.wav");
    zrob_wav(p, 2, 0, 1);
    manifest_testowy("alarm.wav", "ALARM", 2000);
    sciezka(wy, sizeof wy, "lineout.raw");
    snprintf(wyj_audio, sizeof wyj_audio, "{\"backend\":\"plik\",\"urzadzenie\":\"%s\",\"kanaly\":2,\"kanal\":\"lewy\",\"tempo_rzeczywiste\":1}", wy);
    konfiguracja_audio(wyj_audio, 300, 300);
    cykl_zlecenie z = {&konf, "iot-start-A", "ALARM", 0, 0, 0, 0};
    int64_t t0 = czas_monotoniczny_us();
    SPRAWDZ(cykl_wykonaj(&z, &w) == 0);
    double trwal = (double)(czas_monotoniczny_us() - t0) / US_NA_S;
    SPRAWDZ_TEKST(w.wynik, "wykonany_w_calosci");
    SPRAWDZ(w.ramek == 16000 && w.ramek_pliku == 16000);
    SPRAWDZ(w.czas_audio_ms >= 1900 && w.czas_audio_ms <= 2600);
    SPRAWDZ(trwal >= 2.5 && trwal < 4.5);                    /* Tpre + 2 s + Tpost */
    SPRAWDZ(w.ptt_on_us && w.ptt_on_us + 250000 <= w.audio_start_us); /* PTT ON, potem Tpre */
    SPRAWDZ(w.audio_stop_us && w.audio_stop_us + 250000 <= w.ptt_off_us); /* AUDIO STOP, potem Tpost */
    sciezka(p, sizeof p, "ptt.log");
    char *log = czytaj(p, NULL);
    SPRAWDZ_TEKST(log, "ON iot-start-A ALARM\nOFF iot-start-A\n");
    free(log);
    /* LINE OUT: dokładnie próbki pliku na kanale lewym, prawy cichy */
    size_t dl, dl_wav;
    char *raw = czytaj(wy, &dl);
    sciezka(p, sizeof p, "alarm.wav");
    char *wav = czytaj(p, &dl_wav);
    SPRAWDZ(raw && dl == 16000 * 4);
    int zgodne = 1;
    for (size_t i = 0; raw && i < 16000 && dl == 64000; i++) {
        int16_t l = (int16_t)((unsigned char)raw[4 * i] | ((unsigned char)raw[4 * i + 1] << 8));
        int16_t r = (int16_t)((unsigned char)raw[4 * i + 2] | ((unsigned char)raw[4 * i + 3] << 8));
        int16_t z_pliku = (int16_t)((unsigned char)wav[44 + 2 * i] | ((unsigned char)wav[44 + 2 * i + 1] << 8));
        if (l != z_pliku || r != 0) zgodne = 0;
    }
    SPRAWDZ(zgodne);
    free(raw);
    free(wav);
}

static void test_cykl_bledy_audio_09(void) {
    char p[600], wyj_audio[800], wy[700];
    cykl_wynik w;
    nowy_katalog();
    sciezka(p, sizeof p, "alarm.wav");
    zrob_wav(p, 2, 0, 1);
    manifest_testowy("alarm.wav", "ALARM", 2000);
    sciezka(wy, sizeof wy, "lineout.raw");
    snprintf(wyj_audio, sizeof wyj_audio, "{\"backend\":\"plik\",\"urzadzenie\":\"%s\",\"kanaly\":1,\"tempo_rzeczywiste\":1}", wy);
    konfiguracja_audio(wyj_audio, 200, 100);
    /* wygaśnięcie w fazie przygotowania: PTT zwolniony, brak audio */
    cykl_zlecenie z = {&konf, "iot-start-W", "ALARM", czas_systemowy_us() - S(1), 0, 0, 0};
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0);
    SPRAWDZ_TEKST(w.wynik, "wygasla_w_przygotowaniu");
    SPRAWDZ(w.audio_start_us == 0 && w.ptt_on_us == 0 && w.ptt_off_us == 0);
    /* plik uszkodzony: bez PTT */
    sciezka(p, sizeof p, "ptt.log");
    unlink(p);
    sciezka(p, sizeof p, "alarm.wav");
    size_t dl;
    char *d = czytaj(p, &dl);
    d[200] ^= 1;
    zapisz(p, d, dl);
    free(d);
    z.komenda = "iot-start-P";
    z.nie_pozniej_us = 0;
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0);
    SPRAWDZ_TEKST(w.wynik, "blad_przed_startem");
    SPRAWDZ(strstr(w.przyczyna, "suma_niezgodna") != NULL && w.ptt_on_us == 0);
    sciezka(p, sizeof p, "ptt.log");
    SPRAWDZ(access(p, F_OK) != 0);
    /* tor zajęty */
    zrob_wav((sciezka(p, sizeof p, "alarm.wav"), p), 2, 0, 1);
    manifest_testowy("alarm.wav", "ALARM", 2000);
    sciezka(p, sizeof p, "tor.lock");
    int fd = open(p, O_RDWR | O_CREAT, 0600);
    flock(fd, LOCK_EX);
    SPRAWDZ(cykl_tor_zajety(konf.katalog_roboczy) == 1);
    z.komenda = "iot-start-Z";
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0);
    SPRAWDZ_TEKST(w.wynik, "tor_zajety");
    close(fd);
    SPRAWDZ(cykl_tor_zajety(konf.katalog_roboczy) == 0);
}

static void test_blad_i_limit_ptt(void) {
    char p[600], wy[600], wyj_audio[800], log[600], polecenie[750], blad[256];
    cykl_wynik w;
    nowy_katalog();
    sciezka(p, sizeof p, "alarm.wav");
    zrob_wav(p, 1, 0, 1);
    manifest_testowy("alarm.wav", "ALARM", 1000);
    sciezka(wy, sizeof wy, "lineout.raw");
    snprintf(wyj_audio, sizeof wyj_audio, "{\"backend\":\"plik\",\"urzadzenie\":\"%s\",\"kanaly\":1,\"tempo_rzeczywiste\":0}", wy);
    konfiguracja_audio(wyj_audio, 0, 0);
    cykl_zlecenie z = {&konf, "test-ptt", "ALARM", 0, 0, 0, 0};
    sciezka(log, sizeof log, "ptt.log");
    char **on = konf.audio.ptt_wlacz.argv, **off = konf.audio.ptt_wylacz.argv;
    char *oryg_on = on[2], *oryg_off = off[2];
    snprintf(polecenie, sizeof polecenie, "echo ON >> %s; exit 1", log);
    on[2] = polecenie;
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0 && !w.audio_start_us && w.ptt_off_us);
    char *wpisy = czytaj(log, NULL);
    SPRAWDZ_TEKST(wpisy, "ON\nOFF test-ptt\n");
    free(wpisy);
    off[2] = "exit 1";
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0);
    SPRAWDZ_TEKST(w.wynik, "blad_zwolnienia_ptt");
    SPRAWDZ(cykl_ptt_niepotwierdzone(konf.katalog_roboczy));
    on[2] = oryg_on;
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0 && !w.ptt_on_us);
    off[2] = oryg_off;
    SPRAWDZ(cykl_potwierdz_off(&konf, blad, sizeof blad) == 0);
    SPRAWDZ(!cykl_ptt_niepotwierdzone(konf.katalog_roboczy));
    konf.audio.tolerancja_ms = 100;
    off[2] = "sleep 1.25";
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0);
    SPRAWDZ_TEKST(w.wynik, "przekroczono_czas_ptt");
    SPRAWDZ(w.ptt_off_us > w.ptt_on_us && !cykl_ptt_niepotwierdzone(konf.katalog_roboczy));
    off[2] = oryg_off;
}

static void test_cykl_zawieszony_odtwarzacz_fun_06(void) {
    char p[600], wyj_audio[800], fifo[700];
    cykl_wynik w;
    nowy_katalog();
    sciezka(p, sizeof p, "alarm.wav");
    zrob_wav(p, 4, 0, 1);
    manifest_testowy("alarm.wav", "ALARM", 4000);
    sciezka(fifo, sizeof fifo, "zawieszone.fifo");
    mkfifo(fifo, 0600);
    int czytelnik = open(fifo, O_RDONLY | O_NONBLOCK); /* nikt nie czyta: zapis odtwarzacza utknie */
    snprintf(wyj_audio, sizeof wyj_audio, "{\"backend\":\"plik\",\"urzadzenie\":\"%s\",\"kanaly\":2,\"tempo_rzeczywiste\":0}", fifo);
    konfiguracja_audio(wyj_audio, 100, 100);
    cykl_zlecenie z = {&konf, "iot-start-H", "ALARM", 0, 0, 0, 0};
    int64_t t0 = czas_monotoniczny_us();
    SPRAWDZ(cykl_wykonaj(&z, &w) != 0);
    double trwal = (double)(czas_monotoniczny_us() - t0) / US_NA_S;
    SPRAWDZ_TEKST(w.wynik, "przerwany");
    SPRAWDZ(strstr(w.przyczyna, "limit_audio") != NULL);
    SPRAWDZ(trwal > 4.5 && trwal < 7.0); /* 4 s pliku + 1 s tolerancji, potem SIGKILL */
    SPRAWDZ(w.ptt_off_us != 0);          /* PTT zwolniony mimo zawieszenia */
    close(czytelnik);
}

static void test_cykl_w_tle_i_sigterm(void) {
    char p[600], wyj_audio[800], wy[700];
    nowy_katalog();
    sciezka(p, sizeof p, "alarm.wav");
    zrob_wav(p, 3, 0, 1);
    manifest_testowy("alarm.wav", "ALARM", 3000);
    sciezka(wy, sizeof wy, "lineout.raw");
    snprintf(wyj_audio, sizeof wyj_audio, "{\"backend\":\"plik\",\"urzadzenie\":\"%s\",\"kanaly\":1,\"tempo_rzeczywiste\":1}", wy);
    konfiguracja_audio(wyj_audio, 100, 100);
    cykl_zlecenie z = {&konf, "iot-start-T", "ALARM", 0, 0, 0, 0};
    char b[256];
    pid_t pid = cykl_uruchom_w_tle(&z, b, sizeof b);
    SPRAWDZ(pid > 0);
    struct timespec ts = {1, 0};
    nanosleep(&ts, NULL);
    SPRAWDZ(cykl_tor_zajety(konf.katalog_roboczy) == 1);
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
    SPRAWDZ(cykl_tor_zajety(konf.katalog_roboczy) == 0);
    cykl_nazwa_wyniku(&konf, "iot-start-T", p, sizeof p);
    j_wartosc *wyn = wczytaj_json(p);
    SPRAWDZ_TEKST(j_tekst(j_pole(wyn, "wynik")), "przerwany");
    SPRAWDZ(strstr(j_tekst(j_pole(wyn, "przyczyna")) ? j_tekst(j_pole(wyn, "przyczyna")) : "", "przerwano_na_polecenie"));
    SPRAWDZ(strcmp(j_tekst(j_pole(wyn, "ptt_off")), "-") != 0);
    j_zwolnij(wyn);
    sciezka(p, sizeof p, "ptt.log");
    char *log = czytaj(p, NULL);
    SPRAWDZ_TEKST(log, "ON iot-start-T ALARM\nOFF iot-start-T\n");
    free(log);
}

static void test_odbiornik_z_prawdziwym_cyklem(void) {
    char p[600], wyj_audio[800], wy[700], b[256];
    nowy_katalog();
    sciezka(p, sizeof p, "alarm.wav");
    zrob_wav(p, 1, 0, 1);
    const char *manifest = manifest_testowy("alarm.wav", "ALARM", 1000);
    j_wartosc *m = wczytaj_json(manifest);
    j_wartosc *funkcje = j_pole_m(m, "funkcje");
    j_bufor wpis = {0}, tresc = {0};
    j_kanoniczny(j_pole(funkcje, "ALARM"), &wpis);
    j_ustaw(funkcje, "ODWOLANIE", j_parsuj(wpis.dane, wpis.dl, NULL, 0));
    j_kanoniczny(m, &tresc);
    zapisz(manifest, tresc.dane, tresc.dl);
    j_bufor_zwolnij(&tresc);
    j_bufor_zwolnij(&wpis);
    j_zwolnij(m);
    sciezka(wy, sizeof wy, "lineout.raw");
    snprintf(wyj_audio, sizeof wyj_audio, "{\"backend\":\"plik\",\"urzadzenie\":\"%s\",\"kanaly\":1,\"tempo_rzeczywiste\":1}", wy);
    konfiguracja_audio(wyj_audio, 100, 100);
    j_wartosc *s = stan_nowy(T0);
    stan_zapisz(s, konf.plik_stanu, b, sizeof b);
    j_zwolnij(s);
    memset(&tr, 0, sizeof tr);
    zegar_testowy = czas_systemowy_us(); /* nadzorca sprawdza ważność komendy zegarem systemowym */
    odb_inicjuj(&odb, &konf, b, sizeof b);
    odb.transport = transport;
    odb.transport_ctx = &tr;
    odb.teraz = zegar;
    odb.losowosc = pol;
    tr.plan = plan_start_teraz;
    odb_przygotuj(&odb);
    SPRAWDZ(odb.gotowosc_alarm == 1);
    odb_jeden_cykl(&odb);
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "zlecono");
    zegar_testowy += S(10);
    odb_jeden_cykl(&odb); /* tor zajęty albo komenda już obsłużona: brak drugiego cyklu */
    for (int i = 0; i < 60 && strcmp(decyzja("iot-start-A"), "wykonany_w_calosci") != 0; i++) {
        struct timespec ts = {0, 100000000};
        nanosleep(&ts, NULL);
        odb_odbierz_wyniki(&odb);
    }
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "wykonany_w_calosci");
    sciezka(p, sizeof p, "ptt.log");
    char *log = czytaj(p, NULL);
    /* PTT OFF przy starcie usługi (stan bezpieczny), potem jeden pełny cykl */
    SPRAWDZ_TEKST(log, "OFF -\nON iot-start-A ALARM\nOFF iot-start-A\n");
    free(log);
    odb_zwolnij(&odb);
}

static void test_fuzz_json(void) {
    size_t dl;
    char *wzor = czytaj(DANE "/feed-alarm-soia-2026-11-17.json", &dl);
    unsigned long x = 12345;
    for (int i = 0; wzor && i < 20000; i++) {
        char *k = malloc(dl);
        memcpy(k, wzor, dl);
        for (int m = 0; m < 1 + i % 4; m++) {
            x = x * 6364136223846793005UL + 1442695040888963407UL;
            k[(x >> 33) % dl] = (char)(x >> 13);
        }
        j_wartosc *w = j_parsuj(k, (x >> 40) % 3 ? dl : (x >> 20) % dl, NULL, 0);
        if (w) {
            j_bufor b = {0};
            j_kanoniczny(w, &b);
            j_bufor_zwolnij(&b);
            j_zwolnij(w);
        }
        free(k);
    }
    free(wzor);
    SPRAWDZ(1);
}

#include "profil_iot.inc"
#include "petla_iot.inc"

int main(void) {
    struct {
        const char *nazwa;
        void (*f)(void);
    } testy[] = {
        {"json", test_json},
        {"kanoniczny_zgodny_z_python", test_kanoniczny_zgodny_z_python},
        {"podpis_iot_02", test_podpis_iot_02},
        {"alarm_gov_pl", test_alarm_gov_pl},
        {"terc_iot_04", test_terc_iot_04},
        {"czas", test_czas},
        {"profil_iot_kontrakt", test_profil_iot_kontrakt},
        {"profil_iot_pojemnosc", test_profil_iot_pojemnosc},
        {"petla_iot_transport_i_odroczenie", test_petla_iot_transport_i_odroczenie},
        {"ocena", test_ocena},
        {"odbiornik_start_raz_iot_08", test_odbiornik_start_raz_iot_08},
        {"odbiornik_wyniki_i_restart", test_odbiornik_wyniki_i_restart},
        {"odbiornik_obserwacja_i_bledy", test_odbiornik_obserwacja_i_bledy},
        {"odbiornik_http_iot_06", test_odbiornik_http_iot_06},
        {"retencja_iot_09", test_retencja_iot_09},
        {"konfiguracja", test_konfiguracja},
        {"wav", test_wav},
        {"pakiet_audio_04", test_pakiet_audio_04},
        {"cykl_pelny_audio_08", test_cykl_pelny_audio_08},
        {"blad_i_limit_ptt", test_blad_i_limit_ptt},
        {"cykl_bledy_audio_09", test_cykl_bledy_audio_09},
        {"cykl_zawieszony_odtwarzacz_fun_06", test_cykl_zawieszony_odtwarzacz_fun_06},
        {"cykl_w_tle_i_sigterm", test_cykl_w_tle_i_sigterm},
        {"odbiornik_z_prawdziwym_cyklem", test_odbiornik_z_prawdziwym_cyklem},
        {"fuzz_json", test_fuzz_json},
    };
    dziennik_plik = fopen("/dev/null", "w");
    generuj_klucz();
    for (size_t i = 0; i < sizeof testy / sizeof *testy; i++) {
        int przed = n_bledow;
        biezacy_test = testy[i].nazwa;
        testy[i].f();
        printf("%-40s %s\n", testy[i].nazwa, n_bledow == przed ? "ok" : "BŁĄD");
    }
    konf_zwolnij(&konf);
    EVP_PKEY_free(klucz_prywatny);
    printf("\n%d asercji, %d błędów\n", n_asercji, n_bledow);
    return n_bledow ? 1 : 0;
}
