/* dziennik.c */
#include "dziennik.h"

#include <stdarg.h>
#include <sys/time.h>
#include <time.h>

d_poziom dziennik_prog = D_INFO;
FILE *dziennik_plik = NULL;

void dz(d_poziom poziom, const char *fmt, ...) {
    static const char *nazwy[] = {"DEBUG", "INFO", "WARNING", "ERROR"};
    FILE *f = dziennik_plik ? dziennik_plik : stderr;
    struct timeval tv;
    struct tm tm;
    char czas[32];
    va_list ap;
    if (poziom < dziennik_prog) return;
    gettimeofday(&tv, NULL);
    localtime_r(&tv.tv_sec, &tm);
    strftime(czas, sizeof czas, "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(f, "%s,%03d %s ", czas, (int)(tv.tv_usec / 1000), nazwy[poziom]);
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fflush(f);
}
