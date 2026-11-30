/* json.c - ścisły parser JSON i zapis kanoniczny (opis w json.h). */
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define J_MAKS_GLEBOKOSC 64
#define J_MAKS_KLUCZY 4096
#define J_MAKS_ELEMENTOW 100000

typedef struct {
    const unsigned char *p, *k, *poczatek;
    char *blad;
    size_t dl_bledu;
    int glebokosc;
    size_t maks_kluczy;
} parser_t;

static void ustaw_blad(parser_t *ps, const char *opis) {
    if (ps->blad && ps->dl_bledu && !ps->blad[0])
        snprintf(ps->blad, ps->dl_bledu, "%s (bajt %zu)", opis, (size_t)(ps->p - ps->poczatek));
}

int j_bufor_dopisz(j_bufor *b, const void *dane, size_t dl) {
    if (b->dl + dl + 1 > b->poj) {
        size_t nowa = b->poj ? b->poj : 64;
        while (b->dl + dl + 1 > nowa) nowa *= 2;
        char *d = realloc(b->dane, nowa);
        if (!d) return -1;
        b->dane = d;
        b->poj = nowa;
    }
    if (dl) memcpy(b->dane + b->dl, dane, dl);
    b->dl += dl;
    b->dane[b->dl] = '\0';
    return 0;
}

void j_bufor_zwolnij(j_bufor *b) {
    free(b->dane);
    b->dane = NULL;
    b->dl = b->poj = 0;
}

j_wartosc *j_nowy(j_typ typ) {
    j_wartosc *w = calloc(1, sizeof *w);
    if (w) w->typ = typ;
    return w;
}

void j_zwolnij(j_wartosc *w) {
    if (!w) return;
    free(w->tekst);
    for (size_t i = 0; i < w->n_el; i++) j_zwolnij(w->el[i]);
    free(w->el);
    for (size_t i = 0; i < w->n_par; i++) {
        free(w->pary[i].klucz);
        j_zwolnij(w->pary[i].w);
    }
    free(w->pary);
    free(w);
}

/* ---- UTF-8 -------------------------------------------------------------- */

static int utf8_zapisz(j_bufor *b, unsigned long cp) {
    unsigned char t[4];
    size_t n;
    if (cp < 0x80) {
        t[0] = (unsigned char)cp;
        n = 1;
    } else if (cp < 0x800) {
        t[0] = (unsigned char)(0xC0 | (cp >> 6));
        t[1] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        t[0] = (unsigned char)(0xE0 | (cp >> 12));
        t[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        t[2] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        t[0] = (unsigned char)(0xF0 | (cp >> 18));
        t[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        t[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        t[3] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    return j_bufor_dopisz(b, t, n);
}

/* Długość poprawnej sekwencji UTF-8 (bez nadmiarowych kodowań i surogatów) albo 0. */
static size_t utf8_dlugosc(const unsigned char *p, const unsigned char *k) {
    unsigned char c = p[0], lo = 0x80, hi = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) return (k - p >= 2 && (p[1] & 0xC0) == 0x80) ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        if (k - p < 3) return 0;
        if (c == 0xE0) lo = 0xA0;
        if (c == 0xED) hi = 0x9F;
        return (p[1] >= lo && p[1] <= hi && (p[2] & 0xC0) == 0x80) ? 3 : 0;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (k - p < 4) return 0;
        if (c == 0xF0) lo = 0x90;
        if (c == 0xF4) hi = 0x8F;
        return (p[1] >= lo && p[1] <= hi && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) ? 4 : 0;
    }
    return 0;
}

static int hex4(const unsigned char *p, const unsigned char *k, unsigned *wynik) {
    unsigned v = 0;
    if (k - p < 4) return -1;
    for (int i = 0; i < 4; i++) {
        unsigned char c = p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *wynik = v;
    return 0;
}

/* ---- parser -------------------------------------------------------------- */

static void pomin_biale(parser_t *ps) {
    while (ps->p < ps->k && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')) ps->p++;
}

static int slowo(parser_t *ps, const char *s) {
    size_t n = strlen(s);
    if ((size_t)(ps->k - ps->p) >= n && memcmp(ps->p, s, n) == 0) {
        ps->p += n;
        return 1;
    }
    return 0;
}

static int parsuj_tekst(parser_t *ps, char **wynik, size_t *dl) {
    j_bufor b = {0};
    ps->p++; /* cudzysłów otwierający */
    for (;;) {
        if (ps->p >= ps->k) {
            ustaw_blad(ps, "niezakończony tekst");
            goto zle;
        }
        unsigned char c = *ps->p;
        if (c == '"') {
            ps->p++;
            break;
        }
        if (c < 0x20) {
            ustaw_blad(ps, "znak sterujący w tekście");
            goto zle;
        }
        if (c == '\\') {
            if (ps->k - ps->p < 2) {
                ustaw_blad(ps, "niepełna sekwencja ucieczki");
                goto zle;
            }
            unsigned char e = ps->p[1];
            char z;
            ps->p += 2;
            switch (e) {
            case '"': z = '"'; break;
            case '\\': z = '\\'; break;
            case '/': z = '/'; break;
            case 'b': z = '\b'; break;
            case 'f': z = '\f'; break;
            case 'n': z = '\n'; break;
            case 'r': z = '\r'; break;
            case 't': z = '\t'; break;
            case 'u': {
                unsigned cp, nizszy;
                if (hex4(ps->p, ps->k, &cp)) {
                    ustaw_blad(ps, "zła sekwencja \\u");
                    goto zle;
                }
                ps->p += 4;
                if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    ustaw_blad(ps, "samotny surogat");
                    goto zle;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (ps->k - ps->p < 6 || ps->p[0] != '\\' || ps->p[1] != 'u' ||
                        hex4(ps->p + 2, ps->k, &nizszy) || nizszy < 0xDC00 || nizszy > 0xDFFF) {
                        ustaw_blad(ps, "samotny surogat");
                        goto zle;
                    }
                    ps->p += 6;
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (nizszy - 0xDC00);
                }
                if (utf8_zapisz(&b, cp)) goto pamiec;
                continue;
            }
            default:
                ustaw_blad(ps, "nieznana sekwencja ucieczki");
                goto zle;
            }
            if (j_bufor_dopisz(&b, &z, 1)) goto pamiec;
            continue;
        }
        size_t n = 1;
        if (c >= 0x80 && !(n = utf8_dlugosc(ps->p, ps->k))) {
            ustaw_blad(ps, "niepoprawny UTF-8");
            goto zle;
        }
        if (j_bufor_dopisz(&b, ps->p, n)) goto pamiec;
        ps->p += n;
    }
    if (!b.dane && j_bufor_dopisz(&b, "", 0)) goto pamiec;
    *wynik = b.dane;
    *dl = b.dl;
    return 0;
pamiec:
    ustaw_blad(ps, "brak pamięci");
zle:
    free(b.dane);
    return -1;
}

static j_wartosc *parsuj_wartosc(parser_t *ps);

static j_wartosc *parsuj_liczbe(parser_t *ps) {
    int ujemna = 0;
    unsigned long long v = 0;
    if (*ps->p == '-') {
        ujemna = 1;
        ps->p++;
    }
    if (ps->p >= ps->k || *ps->p < '0' || *ps->p > '9') {
        ustaw_blad(ps, "zła liczba");
        return NULL;
    }
    if (*ps->p == '0') {
        ps->p++;
    } else {
        while (ps->p < ps->k && *ps->p >= '0' && *ps->p <= '9') {
            v = v * 10 + (unsigned)(*ps->p - '0');
            if (v > (unsigned long long)J_MAKS_CALKOWITA) {
                ustaw_blad(ps, "liczba poza zakresem 2^53");
                return NULL;
            }
            ps->p++;
        }
    }
    if (ps->p < ps->k && (*ps->p == '.' || *ps->p == 'e' || *ps->p == 'E')) {
        ustaw_blad(ps, "liczba niecałkowita (poza kontraktem)");
        return NULL;
    }
    j_wartosc *w = j_nowy(J_LICZBA);
    if (!w) return NULL;
    w->liczba = ujemna ? -(long long)v : (long long)v;
    return w;
}

static long znajdz(const j_wartosc *o, const char *klucz, size_t dl) {
    for (size_t i = 0; i < o->n_par; i++)
        if (o->pary[i].dl == dl && memcmp(o->pary[i].klucz, klucz, dl) == 0) return (long)i;
    return -1;
}

static int dodaj_pare(j_wartosc *o, char *klucz, size_t dl, j_wartosc *w) {
    if (o->n_par == o->poj) {
        size_t nowa = o->poj ? o->poj * 2 : 8;
        j_para *p = realloc(o->pary, nowa * sizeof *p);
        if (!p) return -1;
        o->pary = p;
        o->poj = nowa;
    }
    o->pary[o->n_par].klucz = klucz;
    o->pary[o->n_par].dl = dl;
    o->pary[o->n_par].w = w;
    o->n_par++;
    return 0;
}

int j_dodaj(j_wartosc *t, j_wartosc *w) {
    if (!t || t->typ != J_TABLICA || !w) {
        j_zwolnij(w);
        return -1;
    }
    if (t->n_el == t->poj) {
        size_t nowa = t->poj ? t->poj * 2 : 8;
        j_wartosc **e = realloc(t->el, nowa * sizeof *e);
        if (!e) {
            j_zwolnij(w);
            return -1;
        }
        t->el = e;
        t->poj = nowa;
    }
    t->el[t->n_el++] = w;
    return 0;
}

static j_wartosc *parsuj_tablice(parser_t *ps) {
    j_wartosc *w = j_nowy(J_TABLICA);
    if (!w) return NULL;
    ps->p++;
    pomin_biale(ps);
    if (ps->p < ps->k && *ps->p == ']') {
        ps->p++;
        return w;
    }
    for (;;) {
        if (w->n_el >= J_MAKS_ELEMENTOW) {
            ustaw_blad(ps, "za dużo elementów tablicy");
            goto zle;
        }
        j_wartosc *e = parsuj_wartosc(ps);
        if (!e || j_dodaj(w, e)) goto zle;
        pomin_biale(ps);
        if (ps->p < ps->k && *ps->p == ',') {
            ps->p++;
            pomin_biale(ps);
            continue;
        }
        if (ps->p < ps->k && *ps->p == ']') {
            ps->p++;
            return w;
        }
        ustaw_blad(ps, "oczekiwano ',' albo ']'");
        goto zle;
    }
zle:
    j_zwolnij(w);
    return NULL;
}

static int porownaj_klucze(const void *a, const void *b) {
    const j_para *x = a, *y = b;
    size_t n = x->dl < y->dl ? x->dl : y->dl;
    int wynik = memcmp(x->klucz, y->klucz, n);
    return wynik ? wynik : (x->dl > y->dl) - (x->dl < y->dl);
}

static j_wartosc *parsuj_obiekt(parser_t *ps) {
    j_wartosc *w = j_nowy(J_OBIEKT);
    if (!w) return NULL;
    ps->p++;
    pomin_biale(ps);
    if (ps->p < ps->k && *ps->p == '}') {
        ps->p++;
        return w;
    }
    for (;;) {
        char *klucz;
        size_t dl;
        if (ps->p >= ps->k || *ps->p != '"') {
            ustaw_blad(ps, "oczekiwano klucza");
            goto zle;
        }
        if (parsuj_tekst(ps, &klucz, &dl)) goto zle;
        if (w->n_par >= ps->maks_kluczy || (ps->maks_kluczy == J_MAKS_KLUCZY && znajdz(w, klucz, dl) >= 0)) {
            free(klucz);
            ustaw_blad(ps, w->n_par >= ps->maks_kluczy ? "za dużo kluczy" : "powtórzony klucz");
            goto zle;
        }
        pomin_biale(ps);
        if (ps->p >= ps->k || *ps->p != ':') {
            free(klucz);
            ustaw_blad(ps, "oczekiwano ':'");
            goto zle;
        }
        ps->p++;
        pomin_biale(ps);
        j_wartosc *e = parsuj_wartosc(ps);
        if (!e) {
            free(klucz);
            goto zle;
        }
        if (dodaj_pare(w, klucz, dl, e)) {
            free(klucz);
            j_zwolnij(e);
            ustaw_blad(ps, "brak pamięci");
            goto zle;
        }
        pomin_biale(ps);
        if (ps->p < ps->k && *ps->p == ',') {
            ps->p++;
            pomin_biale(ps);
            continue;
        }
        if (ps->p < ps->k && *ps->p == '}') {
            if (ps->maks_kluczy != J_MAKS_KLUCZY && w->n_par > 1) {
                qsort(w->pary, w->n_par, sizeof *w->pary, porownaj_klucze);
                for (size_t i = 1; i < w->n_par; i++) {
                    if (porownaj_klucze(&w->pary[i - 1], &w->pary[i]) == 0) {
                        ustaw_blad(ps, "powtórzony klucz");
                        goto zle;
                    }
                }
            }
            ps->p++;
            return w;
        }
        ustaw_blad(ps, "oczekiwano ',' albo '}'");
        goto zle;
    }
zle:
    j_zwolnij(w);
    return NULL;
}

static j_wartosc *parsuj_wartosc(parser_t *ps) {
    j_wartosc *w = NULL;
    if (ps->p >= ps->k) {
        ustaw_blad(ps, "nieoczekiwany koniec danych");
        return NULL;
    }
    if (++ps->glebokosc > J_MAKS_GLEBOKOSC) {
        ustaw_blad(ps, "zbyt głębokie zagnieżdżenie");
        return NULL;
    }
    switch (*ps->p) {
    case '{': w = parsuj_obiekt(ps); break;
    case '[': w = parsuj_tablice(ps); break;
    case '"': {
        char *t;
        size_t dl;
        if (parsuj_tekst(ps, &t, &dl) == 0) {
            w = j_nowy(J_TEKST);
            if (w) {
                w->tekst = t;
                w->dl = dl;
            } else {
                free(t);
            }
        }
        break;
    }
    case 'n': if (slowo(ps, "null")) w = j_nowy(J_NULL); break;
    case 't': if (slowo(ps, "true")) w = j_nowy(J_PRAWDA); break;
    case 'f': if (slowo(ps, "false")) w = j_nowy(J_FALSZ); break;
    default:
        if (*ps->p == '-' || (*ps->p >= '0' && *ps->p <= '9')) w = parsuj_liczbe(ps);
    }
    ps->glebokosc--;
    if (!w) ustaw_blad(ps, "błąd składni");
    return w;
}

j_wartosc *j_parsuj_z_limitem(const char *dane, size_t dl, char *blad, size_t dl_bledu, size_t maks_kluczy) {
    parser_t ps;
    ps.p = ps.poczatek = (const unsigned char *)dane;
    ps.k = ps.p + dl;
    ps.blad = blad;
    ps.dl_bledu = dl_bledu;
    ps.glebokosc = 0;
    ps.maks_kluczy = maks_kluczy;
    if (blad && dl_bledu) blad[0] = '\0';
    pomin_biale(&ps);
    j_wartosc *w = parsuj_wartosc(&ps);
    if (!w) return NULL;
    pomin_biale(&ps);
    if (ps.p != ps.k) {
        ustaw_blad(&ps, "dane po wartości JSON");
        j_zwolnij(w);
        return NULL;
    }
    return w;
}

j_wartosc *j_parsuj(const char *dane, size_t dl, char *blad, size_t dl_bledu) {
    return j_parsuj_z_limitem(dane, dl, blad, dl_bledu, J_MAKS_KLUCZY);
}

/* ---- odczyt i budowa ------------------------------------------------------ */

const j_wartosc *j_pole(const j_wartosc *o, const char *klucz) {
    if (!o || o->typ != J_OBIEKT) return NULL;
    long i = znajdz(o, klucz, strlen(klucz));
    return i >= 0 ? o->pary[i].w : NULL;
}

j_wartosc *j_pole_m(j_wartosc *o, const char *klucz) {
    return (j_wartosc *)j_pole(o, klucz);
}

const char *j_tekst(const j_wartosc *w) {
    if (!w || w->typ != J_TEKST || strlen(w->tekst) != w->dl) return NULL;
    return w->tekst;
}

int j_calkowita(const j_wartosc *w, long long *wynik) {
    if (!w || w->typ != J_LICZBA) return 0;
    if (wynik) *wynik = w->liczba;
    return 1;
}

j_wartosc *j_nowy_tekst(const char *s) {
    j_wartosc *w = j_nowy(J_TEKST);
    if (!w) return NULL;
    w->dl = strlen(s);
    w->tekst = malloc(w->dl + 1);
    if (!w->tekst) {
        free(w);
        return NULL;
    }
    memcpy(w->tekst, s, w->dl + 1);
    return w;
}

j_wartosc *j_nowa_liczba(long long n) {
    j_wartosc *w = j_nowy(J_LICZBA);
    if (w) w->liczba = n;
    return w;
}

int j_ustaw(j_wartosc *o, const char *klucz, j_wartosc *w) {
    if (!o || o->typ != J_OBIEKT || !w) {
        j_zwolnij(w);
        return -1;
    }
    size_t dl = strlen(klucz);
    long i = znajdz(o, klucz, dl);
    if (i >= 0) {
        j_zwolnij(o->pary[i].w);
        o->pary[i].w = w;
        return 0;
    }
    char *k = malloc(dl + 1);
    if (!k) {
        j_zwolnij(w);
        return -1;
    }
    memcpy(k, klucz, dl + 1);
    if (dodaj_pare(o, k, dl, w)) {
        free(k);
        j_zwolnij(w);
        return -1;
    }
    return 0;
}

int j_ustaw_tekst(j_wartosc *o, const char *klucz, const char *tekst) {
    return j_ustaw(o, klucz, j_nowy_tekst(tekst));
}

int j_usun(j_wartosc *o, const char *klucz) {
    if (!o || o->typ != J_OBIEKT) return -1;
    long i = znajdz(o, klucz, strlen(klucz));
    if (i < 0) return -1;
    free(o->pary[i].klucz);
    j_zwolnij(o->pary[i].w);
    memmove(&o->pary[i], &o->pary[i + 1], (o->n_par - (size_t)i - 1) * sizeof *o->pary);
    o->n_par--;
    return 0;
}

j_wartosc *j_kopia(const j_wartosc *w) {
    j_bufor b = {0};
    if (!w || j_kanoniczny(w, &b)) {
        j_bufor_zwolnij(&b);
        return NULL;
    }
    j_wartosc *k = j_parsuj_z_limitem(b.dane, b.dl, NULL, 0, (size_t)-1);
    j_bufor_zwolnij(&b);
    return k;
}

/* ---- zapis kanoniczny ----------------------------------------------------- */

static int zapisz_tekst(j_bufor *b, const char *s, size_t n) {
    static const char hex[] = "0123456789abcdef";
    size_t start = 0;
    if (j_bufor_dopisz(b, "\"", 1)) return -1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        char u[7];
        const char *esc = NULL;
        switch (c) {
        case '"': esc = "\\\""; break;
        case '\\': esc = "\\\\"; break;
        case '\b': esc = "\\b"; break;
        case '\f': esc = "\\f"; break;
        case '\n': esc = "\\n"; break;
        case '\r': esc = "\\r"; break;
        case '\t': esc = "\\t"; break;
        default:
            if (c < 0x20) { /* jak JSON.stringify: \u00xx małymi literami */
                u[0] = '\\'; u[1] = 'u'; u[2] = '0'; u[3] = '0';
                u[4] = hex[c >> 4]; u[5] = hex[c & 15]; u[6] = '\0';
                esc = u;
            }
        }
        if (esc) {
            if (j_bufor_dopisz(b, s + start, i - start) || j_bufor_dopisz(b, esc, strlen(esc))) return -1;
            start = i + 1;
        }
    }
    if (j_bufor_dopisz(b, s + start, n - start) || j_bufor_dopisz(b, "\"", 1)) return -1;
    return 0;
}

/* Porządek kluczy: bajty UTF-8. Dla kluczy ASCII (cały kontrakt) identyczny z
 * Array.prototype.sort() w JavaScripcie. */
static int porownaj_pary(const void *a, const void *b) {
    const j_para *x = *(const j_para *const *)a, *y = *(const j_para *const *)b;
    return porownaj_klucze(x, y);
}

static int zapisz(const j_wartosc *w, j_bufor *b, const char *pomin) {
    char liczba[32];
    switch (w->typ) {
    case J_NULL: return j_bufor_dopisz(b, "null", 4);
    case J_FALSZ: return j_bufor_dopisz(b, "false", 5);
    case J_PRAWDA: return j_bufor_dopisz(b, "true", 4);
    case J_LICZBA:
        snprintf(liczba, sizeof liczba, "%lld", w->liczba);
        return j_bufor_dopisz(b, liczba, strlen(liczba));
    case J_TEKST: return zapisz_tekst(b, w->tekst, w->dl);
    case J_TABLICA:
        if (j_bufor_dopisz(b, "[", 1)) return -1;
        for (size_t i = 0; i < w->n_el; i++)
            if ((i && j_bufor_dopisz(b, ",", 1)) || zapisz(w->el[i], b, NULL)) return -1;
        return j_bufor_dopisz(b, "]", 1);
    case J_OBIEKT: {
        const j_para **t = malloc((w->n_par ? w->n_par : 1) * sizeof *t);
        size_t pomin_dl = pomin ? strlen(pomin) : 0;
        int pierwszy = 1, wynik = 0;
        if (!t) return -1;
        for (size_t i = 0; i < w->n_par; i++) t[i] = &w->pary[i];
        qsort(t, w->n_par, sizeof *t, porownaj_pary);
        if (j_bufor_dopisz(b, "{", 1)) wynik = -1;
        for (size_t i = 0; i < w->n_par && !wynik; i++) {
            if (pomin && t[i]->dl == pomin_dl && memcmp(t[i]->klucz, pomin, pomin_dl) == 0) continue;
            if ((!pierwszy && j_bufor_dopisz(b, ",", 1)) || zapisz_tekst(b, t[i]->klucz, t[i]->dl) ||
                j_bufor_dopisz(b, ":", 1) || zapisz(t[i]->w, b, NULL))
                wynik = -1;
            pierwszy = 0;
        }
        free(t);
        return wynik ? -1 : j_bufor_dopisz(b, "}", 1);
    }
    }
    return -1;
}

int j_kanoniczny(const j_wartosc *w, j_bufor *b) {
    return zapisz(w, b, NULL);
}

int j_kanoniczny_bez(const j_wartosc *o, const char *pomin, j_bufor *b) {
    if (!o || o->typ != J_OBIEKT) return -1;
    return zapisz(o, b, pomin);
}
