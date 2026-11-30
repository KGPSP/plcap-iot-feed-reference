/* Pełna pętla z lokalnymi odpowiedziami HTTP i atrapą adaptera. */
typedef struct {
    int opoznienie_s;
    int odwolanie;
    int wspolna_partia;
    int drugi_start;
    const char *terc_anulowania;
    const char *terc_odwolania;
    long long sekwencja;
    int status;
    const char *retry_after;
} proba_petli_t;

static int transport_petli(void *ctx, const char *url, const char *inm, int timeout,
                          http_odp_t *odp, char *blad, size_t dlb) {
    proba_petli_t *proba = ctx;
    transport_t transport_bazowy = {.status = proba->status, .retry_after = proba->retry_after};
    int rc = transport(&transport_bazowy, url, inm, timeout, odp, blad, dlb);
    if (rc || odp->status != 200) return rc;
    SPRAWDZ(strstr(url, "/api/v1/iot/0.2/feed") != NULL);
    j_wartosc *cmd[4];
    size_t n = 0;
    if (proba->odwolanie) {
        cmd[n++] = komenda((opcje_komendy){.id="all-clear-1", .typ="ALL_CLEAR",
              .sygnal="SIREN_ALL_CLEAR_CONTINUOUS_3M", .terc=proba->terc_odwolania, .okno_s=300});
        j_ustaw_tekst(cmd[n-1], "announcedCommandId", "iot-start-A");
    }
    if (proba->wspolna_partia) cmd[n++] = komenda((opcje_komendy){0});
    if (proba->drugi_start) cmd[n++] = komenda((opcje_komendy){.id="iot-start-B"});
    if (proba->terc_anulowania) {
        cmd[n++] = komenda((opcje_komendy){.id="cancel-B", .typ="CANCEL_PENDING", .zastepuje="iot-start-B",
                               .terc=proba->terc_anulowania});
    }
    char wydano[32];
    czas_iso_formatuj(zegar_testowy, wydano);
    for (size_t i = 0; i < n; i++) {
        j_ustaw(cmd[i], "commandSequence", j_nowa_liczba(zegar_testowy / 1000 + (long long)i));
        if (strcmp(j_tekst(j_pole(cmd[i], "commandType")), "ALL_CLEAR"))
            j_ustaw_tekst(cmd[i], "createdAt", wydano);
    }
    j_wartosc *f = feed(zegar_testowy, cmd, n, (opcje_feedu){.wersja_profilu="0.2", .wersja_slownika="2026.2",
                                                           .sekwencja=proba->sekwencja});
    j_bufor b = {0};
    j_kanoniczny(f, &b);
    j_zwolnij(f);
    free(odp->cialo);
    odp->cialo = b.dane;
    odp->dl = b.dl;
    zegar_testowy += S(proba->opoznienie_s);
    return 0;
}

static void przygotuj_petle_02(proba_petli_t *proba) {
    przygotuj_odbiornik("wykonanie");
    odb_zwolnij(&odb);
    snprintf(konf.wersje_profilu[0], sizeof konf.wersje_profilu[0], "0.2");
    snprintf(konf.wersje_slownika[0], sizeof konf.wersje_slownika[0], "2026.2");
    j_wartosc *stan = stan_nowy(T0);
    char blad[256];
    SPRAWDZ(stan_przypnij(stan, &konf, 1, blad, sizeof blad) == 0);
    SPRAWDZ(stan_zapisz(stan, konf.plik_stanu, blad, sizeof blad) == 0);
    j_zwolnij(stan);
    SPRAWDZ(odb_inicjuj(&odb, &konf, blad, sizeof blad) == 0);
    odb.transport = transport_petli;
    odb.transport_ctx = proba;
    odb.teraz = zegar;
    odb.losowosc = pol;
    odb.zlec_cykl = zlec_test;
    odb.tor_zajety = zajety_test;
    odb.gotowosc_alarm = 1;
}

static void test_petla_iot_transport_i_odroczenie(void) {
    proba_petli_t proba = {.odwolanie=1};
    przygotuj_petle_02(&proba);
    wyk.zajety = 1;
    char *przed = czytaj(konf.plik_stanu, NULL);
    odb_jeden_cykl(&odb);
    char *po = czytaj(konf.plik_stanu, NULL);
    SPRAWDZ_TEKST(przed, po);
    free(po); free(przed);
    SPRAWDZ(odb.odroczona != NULL && wyk.zlecen == 0 && stan_sekwencja(odb.stan) == 0);
    SPRAWDZ(!stan_obsluzone(odb.stan, "all-clear-1"));
    wyk.zajety = 0;
    zegar_testowy += S(1);
    odb_wznow_odroczone(&odb);
    SPRAWDZ(odb.odroczona == NULL && wyk.zlecen == 1);
    SPRAWDZ_TEKST(wyk.decyzja_przed, "w_trakcie");
    SPRAWDZ_TEKST(stan_tekst(odb.stan, "ostatni_etag"), "\"1794916800000\"");
    odb_wznow_odroczone(&odb);
    SPRAWDZ(wyk.zlecen == 1);
    odb_zwolnij(&odb);

    przygotuj_petle_02(&proba);
    wyk.zajety = 1;
    odb_jeden_cykl(&odb);
    zegar_testowy += S(61);
    wyk.zajety = 0;
    odb_wznow_odroczone(&odb);
    SPRAWDZ(!odb.odroczona && !wyk.zlecen && stan_sekwencja(odb.stan) == 0);
    konf.max_rozjazd_s = 120; /* spóźnienie wyłącznie względem TTL koperty */
    proba.opoznienie_s = 61;
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 0 && stan_sekwencja(odb.stan) == 0);
    proba.opoznienie_s = 0;
    proba.status = 429;
    proba.retry_after = "7201";
    SPRAWDZ(odb_jeden_cykl(&odb) == 7201.0);
    proba.status = 503;
    proba.retry_after = "121";
    SPRAWDZ(odb_jeden_cykl(&odb) == 121.0);
    SPRAWDZ(wyk.zlecen == 0 && stan_sekwencja(odb.stan) == 0);
    odb_zwolnij(&odb);

    proba = (proba_petli_t){.odwolanie=1};
    przygotuj_petle_02(&proba);
    wyk.zajety = 1;
    odb_jeden_cykl(&odb);
    proba.status = 503;
    odb_jeden_cykl(&odb);
    wyk.zajety = 0;
    odb_wznow_odroczone(&odb);
    SPRAWDZ(!odb.odroczona && wyk.zlecen == 0 && stan_sekwencja(odb.stan) == 0);
    odb_zwolnij(&odb);

    proba = (proba_petli_t){.odwolanie=1,.wspolna_partia=1};
    przygotuj_petle_02(&proba);
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 1 && odb.partia && odb.nastepna == 1);
    SPRAWDZ_TEKST(decyzja("iot-start-A"), "zlecono");
    SPRAWDZ_TEKST(decyzja("all-clear-1"), "w_trakcie");
    wyk.zajety = 0;
    odb_wznow_odroczone(&odb);
    SPRAWDZ(wyk.zlecen == 2 && !odb.partia);
    SPRAWDZ_TEKST(decyzja("all-clear-1"), "zlecono");
    odb_zwolnij(&odb);

    przygotuj_petle_02(&proba);
    odb_jeden_cykl(&odb);
    SPRAWDZ(wyk.zlecen == 1 && odb.partia);
    zegar_testowy += S(60); /* równy feedExpiresAt, nadal przed końcem okna ALL_CLEAR */
    wyk.zajety = 0;
    odb_wznow_odroczone(&odb);
    SPRAWDZ(wyk.zlecen == 1 && !odb.partia);
    SPRAWDZ_TEKST(decyzja("all-clear-1"), "poza_oknem_przed_wyjsciem");
    odb_zwolnij(&odb);

    /* Regularne kopie 60 s potwierdzają ALL_CLEAR aż do końca wcześniejszego
       alarmu trwającego 180 s; pierwotne okno samej komendy ma 300 s. */
    przygotuj_petle_02(&proba);
    odb_jeden_cykl(&odb);
    for (int sekundy = 30; sekundy <= 180; sekundy += 30) {
        zegar_testowy = T0 + S(sekundy);
        odb_jeden_cykl(&odb);
        odb_wznow_odroczone(&odb);
    }
    SPRAWDZ(wyk.zlecen == 1);
    wyk.zajety = 0;
    odb_wznow_odroczone(&odb);
    SPRAWDZ(wyk.zlecen == 2);
    SPRAWDZ_TEKST(decyzja("all-clear-1"), "zlecono");
    odb_zwolnij(&odb);

    for (int wariant = 0; wariant < 3; wariant++) {
        proba = (proba_petli_t){.odwolanie=1, .wspolna_partia=1};
        przygotuj_petle_02(&proba);
        odb_jeden_cykl(&odb);
        zegar_testowy += S(30);
        if (wariant == 0) proba.odwolanie = 0;
        if (wariant == 1) proba.terc_odwolania = "1465011";
        if (wariant == 2) proba.sekwencja = T0 / 1000;
        odb_jeden_cykl(&odb);
        zegar_testowy += S(31);
        wyk.zajety = 0;
        odb_wznow_odroczone(&odb);
        SPRAWDZ(wyk.zlecen == 1);
        SPRAWDZ_TEKST(decyzja("all-clear-1"), "poza_oknem_przed_wyjsciem");
        odb_zwolnij(&odb);
    }

    /* B był w atomowo przejętej partii, lecz jego adapter jeszcze nie ruszył. */
    for (int lokalne = 0; lokalne <= 1; lokalne++) {
        proba = (proba_petli_t){.wspolna_partia=1, .drugi_start=1};
        przygotuj_petle_02(&proba);
        odb_jeden_cykl(&odb);
        SPRAWDZ(wyk.zlecen == 1);
        proba.terc_anulowania = lokalne ? "2061011" : "1465011";
        zegar_testowy += S(30);
        odb_jeden_cykl(&odb);
        zegar_testowy += S(31);
        wyk.zajety = 0;
        odb_wznow_odroczone(&odb);
        SPRAWDZ(wyk.zlecen == (lokalne ? 1 : 2));
        SPRAWDZ_TEKST(decyzja("iot-start-B"), lokalne ? "anulowana" : "zlecono");
        SPRAWDZ_TEKST(decyzja("iot-start-A"), "zlecono");
        odb_zwolnij(&odb);
    }
}
