/* terc.c - reguła zawierania TERC; odpowiednik terc-match.ts (CAP_ALERT) i wersji Python. */
/* Kod gminy punktu pochodzi z karty konfiguracji i eTERYT GUS. Porównanie
   sprawdza, czy obszar komendy zawiera obszar urządzenia, z zachowaniem rodzaju gminy. */
#include "terc.h"

#include <string.h>

static int bialy(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

/* Kod kanoniczny w `wyj` (2/4/7 cyfr albo "PL"); zwraca długość albo 0 (nierozpoznany). */
static int kod(const char *wej, char wyj[8]) {
    size_t n;
    if (!wej) return 0;
    while (bialy(*wej)) wej++;
    n = strlen(wej);
    while (n && bialy(wej[n - 1])) n--;
    if (n == 2 && (wej[0] == 'P' || wej[0] == 'p') && (wej[1] == 'L' || wej[1] == 'l')) {
        strcpy(wyj, "PL");
        return 2;
    }
    if (n != 2 && n != 4 && n != 7) return 0;
    for (size_t i = 0; i < n; i++)
        if (wej[i] < '0' || wej[i] > '9') return 0;
    memcpy(wyj, wej, n);
    wyj[n] = '\0';
    return (int)n;
}

int terc_obszar_obejmuje(const char *kod_alertu, const char *kod_urzadzenia) {
    char a[8], u[8];
    int la = kod(kod_alertu, a), lu = kod(kod_urzadzenia, u);
    if (!la || !lu) return 0;
    if (strcmp(a, "PL") == 0) return 1;
    if (strcmp(u, "PL") == 0) return 0;
    if (strcmp(a, u) == 0) return 1;
    if (la == 7) /* gmina obejmuje wyłącznie własne części: rodzaj 3 -> 4 i 5 */
        return lu == 7 && memcmp(a, u, 6) == 0 && a[6] == '3' && (u[6] == '4' || u[6] == '5');
    return lu > la && memcmp(u, a, (size_t)la) == 0; /* województwo i powiat: prefiks */
}

int terc_nazwa_geokodu(const char *n) {
    return n && (strcmp(n, "TERYT") == 0 || strcmp(n, "PL-TERYT:TERC-WOJ") == 0 ||
                 strcmp(n, "PL-TERYT:TERC-POW") == 0 || strcmp(n, "PL-TERYT:TERC-GMI") == 0);
}

int terc_kod_urzadzenia(const char *k) {
    size_t n = k ? strlen(k) : 0;
    if (n != 2 && n != 4 && n != 7) return 0;
    for (size_t i = 0; i < n; i++)
        if (k[i] < '0' || k[i] > '9') return 0;
    return 1;
}
