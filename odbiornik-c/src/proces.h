/* proces.h - uruchamianie programu integratora bez powłoki, z limitem czasu (POSIX). */
#ifndef ODB_PROCES_H
#define ODB_PROCES_H

#include <stddef.h>

/* 0 = kod wyjścia 0. Program dostaje IOT_COMMAND_ID i IOT_FUNKCJA. Po limicie - SIGKILL i błąd. */
int proces_uruchom(char *const argv[], const char *komenda, const char *funkcja, int timeout_s, char *blad,
                   size_t dl_bledu);
/* Zamyka deskryptory >= 3 poza wskazanymi (proces potomny po fork). */
void proces_zamknij_deskryptory(const int *zostaw, size_t n);

#endif
