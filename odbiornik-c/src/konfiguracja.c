/* konfiguracja.c - wczytanie i walidacja konfiguracji (fail-closed: nieznane pola są błędem). */
#include "konfiguracja.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "czas.h"
#include "dziennik.h"
#include "json.h"
#include "terc.h"

static int blad_f(char *blad, size_t dlb, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(blad, dlb, fmt, ap);
    va_end(ap);
    return -1;
}

static int czytaj_plik(const char *sciezka, char **dane, size_t *dl) {
    FILE *f = fopen(sciezka, "rb");
    j_bufor b = {0};
    char kawalek[8192];
    size_t n;
    if (!f) return -1;
    while ((n = fread(kawalek, 1, sizeof kawalek, f)) > 0)
        if (j_bufor_dopisz(&b, kawalek, n)) {
            fclose(f);
            j_bufor_zwolnij(&b);
            return -1;
        }
    fclose(f);
    if (!b.dane && j_bufor_dopisz(&b, "", 0)) return -1;
    *dane = b.dane;
    *dl = b.dl;
    return 0;
}

int konf_sciezka(const char *katalog, const char *s, char *wyj, size_t dl) {
    int n = s[0] == '/' ? snprintf(wyj, dl, "%s", s) : snprintf(wyj, dl, "%s/%s", katalog, s);
    return (n < 0 || (size_t)n >= dl) ? -1 : 0;
}

static int sprawdz_pola(const j_wartosc *o, const char *const *znane, const char *gdzie, char *blad, size_t dlb) {
    for (size_t i = 0; i < o->n_par; i++) {
        const char *k = o->pary[i].klucz;
        int ok = k[0] == '_';
        for (size_t z = 0; znane[z] && !ok; z++) ok = strcmp(k, znane[z]) == 0;
        if (!ok) return blad_f(blad, dlb, "nieznane pole konfiguracji: %s%s", gdzie, k);
    }
    return 0;
}

static int tekst(const j_wartosc *o, const char *nazwa, char *wyj, size_t dl, const char *domyslny, char *blad,
                 size_t dlb) {
    const j_wartosc *w = j_pole(o, nazwa);
    const char *t = w ? j_tekst(w) : domyslny;
    if (!t || !t[0]) return blad_f(blad, dlb, "%s: wymagany niepusty tekst", nazwa);
    if (strlen(t) >= dl) return blad_f(blad, dlb, "%s: za długi", nazwa);
    strcpy(wyj, t);
    return 0;
}

static int liczba(const j_wartosc *o, const char *nazwa, int domyslna, int od, int do_, int *wyj, char *blad,
                  size_t dlb) {
    const j_wartosc *w = j_pole(o, nazwa);
    long long v = domyslna;
    if (w && !j_calkowita(w, &v)) return blad_f(blad, dlb, "%s: wymagana liczba całkowita", nazwa);
    if (v < od || v > do_) return blad_f(blad, dlb, "%s: wymagana liczba z zakresu %d-%d", nazwa, od, do_);
    *wyj = (int)v;
    return 0;
}

/* Historyczne listy wersji wolno zachować wyłącznie jako jednoelementowe potwierdzenie profilu. */
static int zgodna_wersja(const j_wartosc *d, const char *pole, const char *wersja, char *blad, size_t dlb) {
    const j_wartosc *lista = j_pole(d, pole);
    if (!lista) return 0;
    const char *jedyna = lista->typ == J_TABLICA && lista->n_el == 1 ? j_tekst(lista->el[0]) : NULL;
    if (!jedyna || strcmp(jedyna, wersja) != 0)
        return blad_f(blad, dlb, "%s: wymagana jedna przypięta wersja %s", pole, wersja);
    return 0;
}

void konf_strumien(const konf_t *k, char *wyj, size_t dl) {
    snprintf(wyj, dl, "%s|%s|%s", k->srodowisko, k->wersje_profilu[0], k->wersje_slownika[0]);
}

int konf_v02(const konf_t *k) {
    return strcmp(k->wersje_profilu[0], "0.2") == 0;
}

static int argv_z(const j_wartosc *w, const char *nazwa, k_argv_t *a, char *blad, size_t dlb) {
    if (!w || w->typ != J_TABLICA || w->n_el == 0 || w->n_el > K_MAKS_ARGV)
        return blad_f(blad, dlb, "%s: wymagana lista argumentów programu (bez powłoki)", nazwa);
    for (size_t i = 0; i < w->n_el; i++) {
        const char *t = j_tekst(w->el[i]);
        if (!t || !t[0]) return blad_f(blad, dlb, "%s: niepoprawny argument", nazwa);
        if (!(a->argv[i] = strdup(t))) return blad_f(blad, dlb, "brak pamięci");
    }
    return 0;
}

int konf_sprawdz_serwer(const char *serwer, int dopusc, char *wyj, size_t dl, char *blad, size_t dlb) {
    char s[256];
    const char *host;
    int https = 0;
    size_t n = strlen(serwer);
    while (n && serwer[n - 1] == '/') n--;
    if (n == 0 || n >= sizeof s) return blad_f(blad, dlb, "serwer: podaj adres, np. https://alarm.soia.info");
    memcpy(s, serwer, n);
    s[n] = '\0';
    if (strncmp(s, "https://", 8) == 0) {
        https = 1;
        host = s + 8;
    } else if (strncmp(s, "http://", 7) == 0) {
        host = s + 7;
    } else {
        return blad_f(blad, dlb, "serwer musi być adresem https://");
    }
    if (!host[0] || strpbrk(host, "/?#@ \\")) return blad_f(blad, dlb, "serwer: podaj sam adres, bez ścieżki");
    if (!https) {
        size_t hl = strcspn(host, host[0] == '[' ? "]" : ":");
        int lokalny = (host[0] == '[' && strncmp(host, "[::1]", 5) == 0) ||
                      (hl == 9 && strncmp(host, "127.0.0.1", 9) == 0) || (hl == 9 && strncmp(host, "localhost", 9) == 0);
        if (!(dopusc && lokalny))
            return blad_f(blad, dlb, "serwer musi być adresem https:// (HTTP tylko lokalnie, na stanowisku testowym)");
        dz(D_WARNING, "Połączenie HTTP bez TLS z %s - dopuszczalne wyłącznie na stanowisku testowym", s);
    }
    if (n >= dl) return blad_f(blad, dlb, "serwer: za długi adres");
    strcpy(wyj, s);
    return 0;
}

static int wczytaj_klucze(const j_wartosc *w, const char *katalog, konf_t *k, char *blad, size_t dlb) {
    static const char *const znane[] = {"kid", "plik_pem", "pem", "odcisk_sha256", "wazny_do", NULL};
    if (!w || w->typ != J_TABLICA || w->n_el == 0 || w->n_el > K_MAKS_KLUCZY)
        return blad_f(blad, dlb, "klucze: wymagany co najmniej jeden zatwierdzony klucz publiczny");
    for (size_t i = 0; i < w->n_el; i++) {
        const j_wartosc *p = w->el[i];
        k_klucz_t *kl = &k->klucze[i];
        char odcisk[80], sciezka[K_SCIEZKA], b2[256];
        char *pem = NULL;
        size_t dl_pem = 0;
        if (!p || p->typ != J_OBIEKT) return blad_f(blad, dlb, "klucze: każda pozycja musi być obiektem");
        if (sprawdz_pola(p, znane, "klucze.", blad, dlb) || tekst(p, "kid", kl->kid, sizeof kl->kid, NULL, blad, dlb) ||
            tekst(p, "odcisk_sha256", odcisk, sizeof odcisk, NULL, blad, dlb))
            return -1;
        for (char *c = odcisk; *c; c++)
            if (*c >= 'A' && *c <= 'F') *c = (char)(*c - 'A' + 'a');
        if (strlen(odcisk) != 64 || strspn(odcisk, "0123456789abcdef") != 64)
            return blad_f(blad, dlb, "klucz %s: odcisk_sha256 musi mieć 64 znaki szesnastkowe", kl->kid);
        if (j_tekst(j_pole(p, "plik_pem"))) {
            if (konf_sciezka(katalog, j_tekst(j_pole(p, "plik_pem")), sciezka, sizeof sciezka) ||
                czytaj_plik(sciezka, &pem, &dl_pem))
                return blad_f(blad, dlb, "klucz %s: nie można odczytać pliku klucza", kl->kid);
        } else if (j_tekst(j_pole(p, "pem"))) {
            pem = strdup(j_tekst(j_pole(p, "pem")));
            dl_pem = pem ? strlen(pem) : 0;
        } else {
            return blad_f(blad, dlb, "klucz %s: podaj plik_pem albo pem", kl->kid);
        }
        kl->klucz = pem ? kr_klucz_z_pem(pem, dl_pem, b2, sizeof b2) : NULL;
        free(pem);
        if (!kl->klucz) return blad_f(blad, dlb, "klucz %s: %s", kl->kid, b2);
        k->n_kluczy = i + 1;
        if (kr_odcisk(kl->klucz, kl->odcisk) || strcmp(kl->odcisk, odcisk) != 0)
            return blad_f(blad, dlb,
                          "klucz %s: odcisk materiału (%s) różni się od zatwierdzonego (%s) - możliwa podmiana "
                          "klucza, nie uruchamiam",
                          kl->kid, kl->odcisk, odcisk);
        const j_wartosc *termin = j_pole(p, "wazny_do");
        if (termin && termin->typ != J_NULL) {
            if (!j_tekst(termin) || czas_data_parsuj(j_tekst(termin), &kl->wazny_do_us))
                return blad_f(blad, dlb, "klucz %s: wazny_do - niepoprawna data", kl->kid);
            kl->ma_termin = 1;
        }
        for (size_t j = 0; j < i; j++)
            if (strcmp(k->klucze[j].kid, kl->kid) == 0) return blad_f(blad, dlb, "klucze: powtórzony kid");
    }
    return 0;
}

static int wczytaj_audio(const j_wartosc *w, const char *katalog, k_audio_t *a, char *blad, size_t dlb) {
    static const char *const znane[] = {"typ", "pakiet", "audio", "ptt", "tpre_ms", "tpost_ms", "tolerancja_ms", NULL};
    static const char *const znane_audio[] = {"backend", "urzadzenie", "kanaly", "kanal", "poziom_db",
                                              "bufor_ms", "tempo_rzeczywiste", NULL};
    static const char *const znane_ptt[] = {"typ", "wlacz", "wylacz", "timeout_s", NULL};
    char tmp[K_SCIEZKA];
    if (sprawdz_pola(w, znane, "wyjscie.", blad, dlb) || tekst(w, "pakiet", tmp, sizeof tmp, NULL, blad, dlb) ||
        konf_sciezka(katalog, tmp, a->pakiet, sizeof a->pakiet))
        return -1;
    const j_wartosc *au = j_pole(w, "audio");
    if (!au || au->typ != J_OBIEKT) return blad_f(blad, dlb, "wyjscie.audio: wymagany obiekt");
    if (sprawdz_pola(au, znane_audio, "wyjscie.audio.", blad, dlb) ||
        tekst(au, "backend", a->backend, sizeof a->backend, NULL, blad, dlb) ||
        tekst(au, "urzadzenie", tmp, sizeof tmp, NULL, blad, dlb) ||
        liczba(au, "kanaly", 2, 1, 2, &a->kanaly_wyjscia, blad, dlb) ||
        tekst(au, "kanal", a->kanal, sizeof a->kanal, "lewy", blad, dlb) ||
        liczba(au, "poziom_db", 0, -60, 0, &a->poziom_db, blad, dlb) ||
        liczba(au, "bufor_ms", 200, 20, 2000, &a->bufor_ms, blad, dlb) ||
        liczba(au, "tempo_rzeczywiste", 1, 0, 1, &a->tempo_rzeczywiste, blad, dlb))
        return -1;
    if (strcmp(a->backend, "alsa") && strcmp(a->backend, "plik"))
        return blad_f(blad, dlb, "wyjscie.audio.backend: dozwolone 'alsa' albo 'plik'");
    if (strcmp(a->kanal, "lewy") && strcmp(a->kanal, "prawy") && strcmp(a->kanal, "oba"))
        return blad_f(blad, dlb, "wyjscie.audio.kanal: dozwolone 'lewy', 'prawy', 'oba'");
    if (strcmp(a->backend, "plik") == 0) {
        if (konf_sciezka(katalog, tmp, a->urzadzenie, sizeof a->urzadzenie)) return blad_f(blad, dlb, "za długa ścieżka");
    } else {
        strcpy(a->urzadzenie, tmp);
    }
    const j_wartosc *ptt = j_pole(w, "ptt");
    if (!ptt || ptt->typ != J_OBIEKT) return blad_f(blad, dlb, "wyjscie.ptt: wymagany obiekt ({\"typ\": \"brak\"} gdy bez PTT)");
    if (sprawdz_pola(ptt, znane_ptt, "wyjscie.ptt.", blad, dlb) ||
        tekst(ptt, "typ", a->ptt_typ, sizeof a->ptt_typ, NULL, blad, dlb) ||
        liczba(ptt, "timeout_s", 5, 1, 30, &a->ptt_timeout_s, blad, dlb))
        return -1;
    if (strcmp(a->ptt_typ, "polecenie") == 0) {
        if (argv_z(j_pole(ptt, "wlacz"), "wyjscie.ptt.wlacz", &a->ptt_wlacz, blad, dlb) ||
            argv_z(j_pole(ptt, "wylacz"), "wyjscie.ptt.wylacz", &a->ptt_wylacz, blad, dlb))
            return -1;
    } else if (strcmp(a->ptt_typ, "brak") != 0) {
        return blad_f(blad, dlb, "wyjscie.ptt.typ: dozwolone 'brak' albo 'polecenie'");
    }
    return liczba(w, "tpre_ms", 500, 0, 10000, &a->tpre_ms, blad, dlb) ||
                   liczba(w, "tpost_ms", 500, 0, 10000, &a->tpost_ms, blad, dlb) ||
                   liczba(w, "tolerancja_ms", 1000, 100, 5000, &a->tolerancja_ms, blad, dlb)
               ? -1
               : 0;
}

int konf_wczytaj(const char *sciezka, konf_t *k, char *blad, size_t dlb) {
    /* Instalator ustala TERC, wersje, klucze oraz wyjście dla konkretnego punktu.
       Pochodzenie tych danych opisuje ../../ZRODLA.md. */
    static const char *const znane[] = {"serwer", "srodowisko", "profil_iot", "wersje_profilu", "wersje_slownika",
                                        "klasa_urzadzenia", "terc", "klucze", "plik_stanu", "tryb", "okres_s",
                                        "timeout_s", "max_rozjazd_zegara_s", "wyjscie", "dopusc_http_lokalny", NULL};
    /* realpath wymaga bufora PATH_MAX. Pola konfiguracji mają własne limity. */
    char *dane = NULL, katalog[PATH_MAX], tmp[K_SCIEZKA], tryb[32], bl[256];
    size_t dl = 0;
    j_wartosc *d = NULL;
    int wynik = -1;
    memset(k, 0, sizeof *k);
    if (dlb) blad[0] = '\0';
    if (!realpath(sciezka, katalog)) return blad_f(blad, dlb, "nie można odczytać konfiguracji %s", sciezka);
    char *ukosnik = strrchr(katalog, '/');
    if (ukosnik) *ukosnik = '\0';
    if (czytaj_plik(sciezka, &dane, &dl)) return blad_f(blad, dlb, "nie można odczytać konfiguracji %s", sciezka);
    d = j_parsuj(dane, dl, bl, sizeof bl);
    free(dane);
    if (!d || d->typ != J_OBIEKT) {
        blad_f(blad, dlb, "konfiguracja nie jest obiektem JSON: %s", d ? "" : bl);
        goto koniec;
    }
    if (sprawdz_pola(d, znane, "", blad, dlb)) goto koniec;
    const j_wartosc *dop = j_pole(d, "dopusc_http_lokalny");
    k->dopusc_http_lokalny = dop && dop->typ == J_PRAWDA;
    if (tekst(d, "serwer", tmp, sizeof tmp, NULL, blad, dlb) ||
        konf_sprawdz_serwer(tmp, k->dopusc_http_lokalny, k->serwer, sizeof k->serwer, blad, dlb) ||
        tekst(d, "srodowisko", k->srodowisko, sizeof k->srodowisko, NULL, blad, dlb) ||
        tekst(d, "klasa_urzadzenia", k->klasa, sizeof k->klasa, NULL, blad, dlb) ||
        tekst(d, "profil_iot", k->wersje_profilu[0], sizeof k->wersje_profilu[0], "0.1", blad, dlb))
        goto koniec;
    if (strcmp(k->wersje_profilu[0], "0.1") != 0 && !konf_v02(k)) {
        blad_f(blad, dlb, "profil_iot: obsługiwane wersje 0.1 i 0.2");
        goto koniec;
    }
    if ((strcmp(k->srodowisko, "demo") && strcmp(k->srodowisko, "production")) ||
        strcmp(k->klasa, "SIREN_CONTROLLER")) {
        blad_f(blad, dlb, "wymagane środowisko demo/production oraz klasa SIREN_CONTROLLER");
        goto koniec;
    }
    strcpy(k->wersje_slownika[0], konf_v02(k) ? "2026.2" : "2026.1");
    k->n_wp = k->n_ws = 1;
    if (zgodna_wersja(d, "wersje_profilu", k->wersje_profilu[0], blad, dlb) ||
        zgodna_wersja(d, "wersje_slownika", k->wersje_slownika[0], blad, dlb)) goto koniec;

    const j_wartosc *terc = j_pole(d, "terc");
    if (!terc || terc->typ != J_TABLICA || terc->n_el == 0 || terc->n_el > K_MAKS_TERC) {
        blad_f(blad, dlb, "terc: wymagana niepusta lista kodów");
        goto koniec;
    }
    for (size_t i = 0; i < terc->n_el; i++) {
        const char *kod = j_tekst(terc->el[i]);
        if (!terc_kod_urzadzenia(kod)) {
            blad_f(blad, dlb, "terc: '%s' nie jest kodem TERC (2, 4 albo 7 cyfr; gmina z cyfrą rodzaju)",
                   kod ? kod : "?");
            goto koniec;
        }
        strcpy(k->terc[i], kod);
        if (strlen(kod) < 7)
            dz(D_WARNING,
               "terc %s: kod %zu-cyfrowy. Alert narysowany na mapie niesie kody GMIN, więc to urządzenie go "
               "pominie. Konfiguruj kodem gminy (7 cyfr) - IOT-CONF-039a.",
               kod, strlen(kod));
    }
    k->n_terc = terc->n_el;

    if (wczytaj_klucze(j_pole(d, "klucze"), katalog, k, blad, dlb)) goto koniec;
    if (tekst(d, "tryb", tryb, sizeof tryb, "obserwacja", blad, dlb)) goto koniec;
    if (strcmp(tryb, "obserwacja") && strcmp(tryb, "wykonanie")) {
        blad_f(blad, dlb, "tryb: dozwolone 'obserwacja' albo 'wykonanie'");
        goto koniec;
    }
    k->wykonanie = strcmp(tryb, "wykonanie") == 0;
    if (liczba(d, "okres_s", 30, 5, 60, &k->okres_s, blad, dlb) ||
        liczba(d, "timeout_s", 10, 1, 30, &k->timeout_s, blad, dlb) ||
        liczba(d, "max_rozjazd_zegara_s", 30, 1, 300, &k->max_rozjazd_s, blad, dlb))
        goto koniec;
    if (k->okres_s > 30) dz(D_WARNING, "okres_s=%d: zalecany okres to 30 s (okno startu komendy trwa 180 s)", k->okres_s);
    if (k->timeout_s >= k->okres_s) {
        blad_f(blad, dlb, "timeout_s musi być krótszy niż okres_s");
        goto koniec;
    }
    if (tekst(d, "plik_stanu", tmp, sizeof tmp, NULL, blad, dlb) ||
        konf_sciezka(katalog, tmp, k->plik_stanu, sizeof k->plik_stanu)) {
        if (!blad[0]) blad_f(blad, dlb, "plik_stanu: za długa ścieżka");
        goto koniec;
    }
    strcpy(k->katalog_roboczy, k->plik_stanu);
    ukosnik = strrchr(k->katalog_roboczy, '/');
    if (ukosnik) *ukosnik = '\0';

    const j_wartosc *wy = j_pole(d, "wyjscie");
    if (!wy) {
        strcpy(k->wyjscie_typ, "symulacja");
    } else if (wy->typ != J_OBIEKT || tekst(wy, "typ", k->wyjscie_typ, sizeof k->wyjscie_typ, NULL, blad, dlb)) {
        if (!blad[0]) blad_f(blad, dlb, "wyjscie: wymagany obiekt z polem typ");
        goto koniec;
    } else if (strcmp(k->wyjscie_typ, "audio") == 0) {
        if (wczytaj_audio(wy, katalog, &k->audio, blad, dlb)) goto koniec;
    } else if (strcmp(k->wyjscie_typ, "symulacja") != 0) {
        blad_f(blad, dlb, "wyjscie.typ: dozwolone 'audio' albo 'symulacja'");
        goto koniec;
    }
    wynik = 0;
koniec:
    j_zwolnij(d);
    if (wynik) konf_zwolnij(k);
    return wynik;
}

static void zwolnij_argv(k_argv_t *a) {
    for (int i = 0; i < K_MAKS_ARGV && a->argv[i]; i++) {
        free(a->argv[i]);
        a->argv[i] = NULL;
    }
}

void konf_zwolnij(konf_t *k) {
    for (size_t i = 0; i < K_MAKS_KLUCZY; i++) {
        kr_klucz_zwolnij(k->klucze[i].klucz);
        k->klucze[i].klucz = NULL;
    }
    zwolnij_argv(&k->audio.ptt_wlacz);
    zwolnij_argv(&k->audio.ptt_wylacz);
}

size_t konf_aktywne_klucze(const konf_t *k, int64_t teraz_us, kr_wpis *wyj, size_t maks) {
    size_t n = 0;
    for (size_t i = 0; i < k->n_kluczy && n < maks; i++) {
        if (k->klucze[i].ma_termin && teraz_us >= k->klucze[i].wazny_do_us) continue;
        wyj[n].kid = k->klucze[i].kid;
        wyj[n].klucz = k->klucze[i].klucz;
        n++;
    }
    return n;
}
