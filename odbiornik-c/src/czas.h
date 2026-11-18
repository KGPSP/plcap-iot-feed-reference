/* czas.h - znaczniki czasu w mikrosekundach od epoki (UTC), bez zależności od strefy systemu. */
#ifndef ODB_CZAS_H
#define ODB_CZAS_H

#include <stdint.h>

#define US_NA_S 1000000LL

/* "2026-11-17T15:30:10.000Z" albo z przesunięciem "+01:00"; ułamek 1-6 cyfr. 0 = ok. */
int czas_iso_parsuj(const char *s, int64_t *us);
/* Format jak w feedzie: YYYY-MM-DDTHH:MM:SS.mmmZ (milisekundy obcięte). */
void czas_iso_formatuj(int64_t us, char wynik[32]);
/* Nagłówek HTTP Date / Retry-After w formacie IMF-fixdate. 0 = ok. */
int czas_http_parsuj(const char *s, int64_t *us);
/* "YYYY-MM-DD" (północ UTC) albo pełny znacznik ISO. 0 = ok. */
int czas_data_parsuj(const char *s, int64_t *us);

int64_t czas_systemowy_us(void);
int64_t czas_monotoniczny_us(void);

#endif
