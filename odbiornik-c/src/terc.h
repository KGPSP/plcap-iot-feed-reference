/* terc.h - reguła zawierania TERC (ADR-0070, IOT-CONF-035..039). */
#ifndef ODB_TERC_H
#define ODB_TERC_H

/* 1: obszar alertu obejmuje cały teren urządzenia (równy albo nadrzędny). Fail-closed. */
int terc_obszar_obejmuje(const char *kod_alertu, const char *kod_urzadzenia);
/* 1: valueName geokodu niesie kod TERC (SIMC/ULIC i inne rejestry - nie). */
int terc_nazwa_geokodu(const char *value_name);
/* 1: dokładnie 2, 4 albo 7 cyfr ASCII, bez spacji - kod terenu w konfiguracji. */
int terc_kod_urzadzenia(const char *kod);

#endif
