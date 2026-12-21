/* Próby oceny podpisanej koperty i trwałej historii. Bez transportu i adaptera. */
static const opcje_feedu opcje_02 = {.wersja_profilu = "0.2", .wersja_slownika = "2026.2"};

static int zapisz_i_wczytaj_konfiguracje(j_wartosc *d, const char *sciezka_konf, konf_t *k) {
    char blad[256];
    j_bufor b = {0};
    if (j_kanoniczny(d, &b)) return -1;
    zapisz(sciezka_konf, b.dane, b.dl);
    j_bufor_zwolnij(&b);
    konf_zwolnij(k);
    return konf_wczytaj(sciezka_konf, k, blad, sizeof blad);
}

static void test_profil_iot_kontrakt(void) {
    char plik[600], blad[256];
    nowy_katalog();
    konfiguracja("obserwacja", "2061011", NULL);
    sciezka(plik, sizeof plik, "konfiguracja.json");
    j_wartosc *d = wczytaj_json(plik), *stan = stan_nowy(T0);
    j_ustaw_tekst(d, "profil_iot", "0.2");
    /* Stare listy 0.1 nie pasują do nowo wybranego profilu. */
    SPRAWDZ(zapisz_i_wczytaj_konfiguracje(d, plik, &konf) != 0);
    j_usun(d, "wersje_profilu");
    j_usun(d, "wersje_slownika");
    SPRAWDZ(zapisz_i_wczytaj_konfiguracje(d, plik, &konf) == 0 && konf_v02(&konf));
    SPRAWDZ(stan_przypnij(stan, &konf, 0, blad, sizeof blad) != 0);
    SPRAWDZ(stan_przypnij(stan, &konf, 1, blad, sizeof blad) == 0);
    SPRAWDZ_TEKST(stan_tekst(stan, "strumien"), "demo|0.2|2026.2");
    ocena_t oc = {0};
    opcje_komendy odwolanie = {.id = "clear-1", .typ = "ALL_CLEAR", .sygnal = "SIREN_ALL_CLEAR_CONTINUOUS_3M", .okno_s = 300};
    j_wartosc *k[4], *f;
    k[0] = komenda(odwolanie);
    k[1] = komenda((opcje_komendy){.id = "local-start"});
    k[2] = komenda((opcje_komendy){.id = "foreign-cancel", .typ = "CANCEL_PENDING", .terc = "1465011", .zastepuje = "local-start"});
    k[3] = komenda(odwolanie);
    f = feed(T0, k, 4, opcje_02);
    SPRAWDZ(ocen_feed(f, stan, &konf, T0, &oc));
    SPRAWDZ(oc.do_uruchomienia.n == 2 && oc.do_uruchomienia.el[0] == k[1] && oc.do_uruchomienia.el[1] == k[0]);
    SPRAWDZ(oc.anulowane.n == 0 && oc.przetworzone_anulowania.n == 0 && oc.pominiete_id.n == 1);
    SPRAWDZ(ocena_retencja(k[0], &konf, 0) == T0 + S(300 + 180 + 86400));
    ocena_zwolnij(&oc);
    j_zwolnij(f);

    k[0] = komenda((opcje_komendy){.id = "local-start"});
    k[1] = komenda((opcje_komendy){.id = "exercise-cancel", .typ = "CANCEL_PENDING", .cap_status = "Exercise",
                                   .zastepuje = "local-start"});
    f = feed(T0, k, 2, opcje_02);
    SPRAWDZ(ocen_feed(f, stan, &konf, T0, &oc) && oc.do_uruchomienia.n == 1 && oc.anulowane.n == 0);
    SPRAWDZ(oc.przetworzone_anulowania.n == 0 && oc.pominiete_powod.n == 1);
    if (oc.pominiete_powod.n) SPRAWDZ_TEKST(oc.pominiete_powod.el[0], "capStatus:Exercise");
    ocena_zwolnij(&oc);
    j_zwolnij(f);

    for (int wariant = 0; wariant < 4; wariant++) {
        k[0] = komenda((opcje_komendy){0});
        k[1] = komenda(odwolanie);
        if (wariant == 0) j_usun(k[1], "announcedCommandId");
        if (wariant == 1) j_ustaw_tekst(k[1], "announcedCommandId", "");
        if (wariant == 2) j_dodaj(j_pole_m(k[1], "replacesCommandIds"), j_nowy_tekst("iot-start-A"));
        if (wariant == 3) j_ustaw_tekst(k[0], "announcedCommandId", "inny");
        f = feed(T0, k, 2, opcje_02);
        SPRAWDZ(!ocen_feed(f, stan, &konf, T0, &oc) && oc.do_uruchomienia.n == 0);
        SPRAWDZ_TEKST(oc.powod, wariant == 3 ? "unexpected-announced-command-id" : "all-clear-reference");
        ocena_zwolnij(&oc);
        j_zwolnij(f);
    }
    odwolanie.okno_s = 299;
    odwolanie.terc = "1465011";
    k[0] = komenda((opcje_komendy){0});
    k[1] = komenda(odwolanie);
    f = feed(T0, k, 2, opcje_02);
    SPRAWDZ(!ocen_feed(f, stan, &konf, T0, &oc) && oc.do_uruchomienia.n == 0);
    SPRAWDZ_TEKST(oc.powod, "all-clear-window");
    ocena_zwolnij(&oc);
    j_zwolnij(f);
    f = feed(T0, NULL, 0, (opcje_feedu){0});
    SPRAWDZ(!ocen_feed(f, stan, &konf, T0, &oc));
    SPRAWDZ_TEKST(oc.powod, "nieobslugiwana_wersja_profilu:0.1");
    j_ustaw_tekst(f, "environment", "production"); /* wcześniejsza treść już nie odpowiada podpisowi */
    SPRAWDZ(!ocen_feed(f, stan, &konf, T0, &oc));
    SPRAWDZ_TEKST(oc.powod, "podpis_niepoprawny");
    j_zwolnij(f);
    ocena_zwolnij(&oc);
    j_usun(d, "profil_iot");
    SPRAWDZ(zapisz_i_wczytaj_konfiguracje(d, plik, &konf) == 0 && !konf_v02(&konf));
    SPRAWDZ(stan_przypnij(stan, &konf, 0, blad, sizeof blad) != 0);
    j_ustaw_tekst(d, "klasa_urzadzenia", "DISPLAY");
    SPRAWDZ(zapisz_i_wczytaj_konfiguracje(d, plik, &konf) != 0);
    j_zwolnij(d);
    j_zwolnij(stan);
}

static void test_profil_iot_pojemnosc(void) {
    char blad[256], plik[600], id[32];
    int brak, ostrzezenie;
    nowy_katalog();
    konfiguracja("obserwacja", "2061011", NULL);
    strcpy(konf.wersje_profilu[0], "0.2");
    strcpy(konf.wersje_slownika[0], "2026.2");
    j_wartosc *s = stan_nowy(T0);
    SPRAWDZ(stan_przypnij(s, &konf, 1, blad, sizeof blad) == 0);
    j_wartosc *komendy = stan_sekcja(s, "komendy");
    /* Przekraczamy limit liczby pól parsera sieciowego. Stan musi dać się odtworzyć. */
    for (size_t i = 0; i < 4100; i++) {
        snprintf(id, sizeof id, "history-%zu", i);
        j_ustaw(komendy, id, stan_nowy_rekord("zlecono", T0, T0 + S(1)));
    }
    sciezka(plik, sizeof plik, "historia.json");
    const char *brak_historii = "{\"wersja_stanu\":1,\"ostatnia_sekwencja\":1,\"oczekujace\":{},\"obserwacje\":{}}";
    const char *mieszany = "{\"wersja_stanu\":1,\"ostatnia_sekwencja\":1,\"komendy\":{},\"oczekujace\":{},\"obserwacje\":{},\"tombstones\":[]}";
    zapisz(plik, brak_historii, strlen(brak_historii));
    SPRAWDZ(stan_wczytaj(plik, &brak, blad, sizeof blad) == NULL && !brak);
    zapisz(plik, mieszany, strlen(mieszany));
    SPRAWDZ(stan_wczytaj(plik, &brak, blad, sizeof blad) == NULL && !brak);
    SPRAWDZ(stan_zapisz(s, plik, blad, sizeof blad) == 0);
    j_zwolnij(s);
    s = stan_wczytaj(plik, &brak, blad, sizeof blad);
    SPRAWDZ(s && stan_przypnij(s, &konf, 0, blad, sizeof blad) == 0);
    if (!s) return;
    stan_przytnij(s, T0 + S(1));
    j_wartosc *t = j_pole_m(s, "tombstones");
    SPRAWDZ(t && t->n_el == 4100 && stan_sekcja(s, "komendy")->n_par == 0);
    SPRAWDZ(stan_obsluzone(s, "history-4099"));
    for (size_t i = 4100; i < STAN_MAKS_ID; i++) {
        snprintf(id, sizeof id, "history-%zu", i);
        j_dodaj(t, j_nowy_tekst(id));
    }
    const char *known[] = {"history-100"};
    SPRAWDZ(stan_pojemnosc(s, known, 1, &ostrzezenie) == 0 && ostrzezenie);
    const char *inne[] = {"nowe-id"};
    SPRAWDZ(stan_pojemnosc(s, inne, 1, &ostrzezenie) != 0);
    j_wartosc *k[1] = {komenda((opcje_komendy){.id = "nowe-id"})};
    j_wartosc *f = feed(T0, k, 1, opcje_02);
    ocena_t oc;
    SPRAWDZ(!ocen_feed(f, s, &konf, T0, &oc) && oc.do_uruchomienia.n == 0);
    SPRAWDZ_TEKST(oc.powod, "capacity-exceeded");
    ocena_zwolnij(&oc);
    j_zwolnij(f);
    j_zwolnij(s);

    char *dlugie = malloc(STAN_MAKS_BAJTOW_ID);
    SPRAWDZ(dlugie != NULL);
    if (!dlugie) return;
    memset(dlugie, 'A', STAN_MAKS_BAJTOW_ID);
    dlugie[STAN_MAKS_BAJTOW_ID - 4] = '\0'; /* [ + " + ID + " + ] */
    const char *ids[] = {dlugie};
    SPRAWDZ(stan_pojemnosc(NULL, ids, 1, &ostrzezenie) == 0 && ostrzezenie);
    dlugie[3] = '"'; /* dodatkowy bajt escapowania */
    SPRAWDZ(stan_pojemnosc(NULL, ids, 1, &ostrzezenie) != 0);
    free(dlugie);
}
