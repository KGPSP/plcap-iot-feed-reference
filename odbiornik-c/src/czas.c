/* czas.c - parsowanie i formatowanie czasu (algorytmy dni od epoki: H. Hinnant). */
#include "czas.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int cyfry(const char *s, int n, int *v) {
    int x = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        x = x * 10 + (s[i] - '0');
    }
    *v = x;
    return 0;
}

static int dni_w_miesiacu(int r, int m) {
    static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m == 2 && ((r % 4 == 0 && r % 100 != 0) || r % 400 == 0)) return 29;
    return d[m - 1];
}

static int64_t dni_od_epoki(int64_t r, unsigned m, unsigned d) {
    r -= m <= 2;
    int64_t era = (r >= 0 ? r : r - 399) / 400;
    unsigned roe = (unsigned)(r - era * 400);
    unsigned dor = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = roe * 365 + roe / 4 - roe / 100 + dor;
    return era * 146097 + (int64_t)doe - 719468;
}

static void data_z_dni(int64_t z, int64_t *r, unsigned *m, unsigned *d) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned roe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    unsigned dor = doe - (365 * roe + roe / 4 - roe / 100);
    unsigned mp = (5 * dor + 2) / 153;
    *d = dor - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *r = (int64_t)roe + era * 400 + (*m <= 2);
}

static int64_t sklej(int r, int mi, int d, int g, int mn, int s) {
    return (dni_od_epoki(r, (unsigned)mi, (unsigned)d) * 86400 + g * 3600 + mn * 60 + s) * US_NA_S;
}

int czas_iso_parsuj(const char *s, int64_t *us) {
    int r, mi, d, g, mn, sek;
    long ulamek = 0;
    int64_t przesuniecie = 0;
    if (!s || strlen(s) < 20) return -1;
    if (cyfry(s, 4, &r) || s[4] != '-' || cyfry(s + 5, 2, &mi) || s[7] != '-' || cyfry(s + 8, 2, &d) ||
        s[10] != 'T' || cyfry(s + 11, 2, &g) || s[13] != ':' || cyfry(s + 14, 2, &mn) || s[16] != ':' ||
        cyfry(s + 17, 2, &sek))
        return -1;
    if (mi < 1 || mi > 12 || d < 1 || d > dni_w_miesiacu(r, mi) || g > 23 || mn > 59 || sek > 59) return -1;
    const char *p = s + 19;
    if (*p == '.') {
        int k = 0;
        for (p++; *p >= '0' && *p <= '9'; p++) {
            if (k == 6) return -1;
            ulamek = ulamek * 10 + (*p - '0');
            k++;
        }
        if (k == 0) return -1;
        for (; k < 6; k++) ulamek *= 10;
    }
    if (*p == 'Z') {
        p++;
    } else if (*p == '+' || *p == '-') {
        int oh, om;
        if (cyfry(p + 1, 2, &oh) || p[3] != ':' || cyfry(p + 4, 2, &om) || oh > 23 || om > 59) return -1;
        przesuniecie = (int64_t)(oh * 3600 + om * 60) * (*p == '+' ? 1 : -1);
        p += 6;
    } else {
        return -1;
    }
    if (*p) return -1;
    *us = sklej(r, mi, d, g, mn, sek) - przesuniecie * US_NA_S + ulamek;
    return 0;
}

void czas_iso_formatuj(int64_t us, char w[32]) {
    int64_t s = us >= 0 ? us / US_NA_S : -((-us + US_NA_S - 1) / US_NA_S);
    int ms = (int)((us - s * US_NA_S) / 1000);
    int64_t dni = s >= 0 ? s / 86400 : -((-s + 86399) / 86400);
    int sd = (int)(s - dni * 86400);
    int64_t r;
    unsigned m, d;
    data_z_dni(dni, &r, &m, &d);
    snprintf(w, 32, "%04lld-%02u-%02uT%02d:%02d:%02d.%03dZ", (long long)r, m, d, sd / 3600, sd / 60 % 60,
             sd % 60, ms);
}

int czas_http_parsuj(const char *s, int64_t *us) {
    static const char *mies[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                 "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int d, r, g, mn, sek, mi = 0;
    const char *p = s ? strchr(s, ',') : NULL;
    if (!p || p[1] != ' ') return -1;
    p += 2; /* "17 Nov 2026 15:30:10 GMT" */
    if (strlen(p) != 24 || cyfry(p, 2, &d) || p[2] != ' ' || p[6] != ' ' || cyfry(p + 7, 4, &r) ||
        p[11] != ' ' || cyfry(p + 12, 2, &g) || p[14] != ':' || cyfry(p + 15, 2, &mn) || p[17] != ':' ||
        cyfry(p + 18, 2, &sek) || strcmp(p + 20, " GMT") != 0)
        return -1;
    for (int i = 0; i < 12; i++)
        if (strncmp(p + 3, mies[i], 3) == 0) mi = i + 1;
    if (!mi || d < 1 || d > dni_w_miesiacu(r, mi) || g > 23 || mn > 59 || sek > 60) return -1;
    *us = sklej(r, mi, d, g, mn, sek > 59 ? 59 : sek);
    return 0;
}

int czas_data_parsuj(const char *s, int64_t *us) {
    int r, mi, d;
    if (s && strlen(s) == 10 && !cyfry(s, 4, &r) && s[4] == '-' && !cyfry(s + 5, 2, &mi) && s[7] == '-' &&
        !cyfry(s + 8, 2, &d)) {
        if (mi < 1 || mi > 12 || d < 1 || d > dni_w_miesiacu(r, mi)) return -1;
        *us = sklej(r, mi, d, 0, 0, 0);
        return 0;
    }
    return czas_iso_parsuj(s, us);
}

int64_t czas_systemowy_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * US_NA_S + t.tv_nsec / 1000;
}

int64_t czas_monotoniczny_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * US_NA_S + t.tv_nsec / 1000;
}
