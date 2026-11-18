/* dziennik.h - wpisy "zdarzenie=... klucz=wartość" na stderr (journald). */
#ifndef ODB_DZIENNIK_H
#define ODB_DZIENNIK_H

#include <stdio.h>

typedef enum { D_DEBUG, D_INFO, D_WARNING, D_ERROR } d_poziom;

extern d_poziom dziennik_prog;
extern FILE *dziennik_plik; /* domyślnie stderr; testy podmieniają */

void dz(d_poziom poziom, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

#endif
