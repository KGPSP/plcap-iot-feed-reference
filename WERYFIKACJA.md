# Weryfikacja odbiorników Python i C

Wynik próby zapisz z datą, wersją klienta, konfiguracją środowiska i dowodem. Przy wyniku dotyczącym wyjścia wpisz miejsce pomiaru. Przykładami są plik PCM, wirtualne urządzenie ALSA, tester wejścia i rzeczywisty LINE OUT.

## Testy do odtworzenia

| Próba | Oczekiwany wynik | Jak sprawdzić |
|---|---|---|
| Profil i połączenie | Właściwe środowisko, wersje, klucz, zegar i poprawny podpis | Polecenie `sprawdz` w obserwacji. W publicznym odczycie użyj bieżących metadanych. |
| Podpis | Poprawna próbka przechodzi. Zmieniona treść, inny klucz i inny zakres podpisu są odrzucane | Złoty wektor i próbka z 17.11.2026. `TestPodpis` w Pythonie, `podpis_iot_02` w C. |
| Obszar i status | Własna gmina i obszar nadrzędny przechodzą. Obcy TERC, SIMC i `Exercise` są pomijane | Scenariusze `start`, `obcy-teren`, `simc`, `cwiczenie` oraz testy TERC. |
| Czas | Oczekujący start czeka na świeżą kopię. Po terminie start jest pomijany | Sprawdź obie granice okna. Uwzględnij odpowiedź, która wygasła podczas transportu, oraz przygotowanie wyjścia trwające do końca okna. |
| Anulowanie | Stan oczekujący przechodzi w `anulowana`. Rozpoczęty cykl zachowuje swój przebieg | Scenariusz `anulowanie`. Własny klient sprawdź także z anulowaniem i startem w tej samej kopii. |
| Trwały stan | Ten sam `iotCommandId` daje najwyżej jedną próbę. Stara sekwencja, przerwany zapis i restart nie powodują ponownej emisji | Testy historii i restartu. Sprawdź także brak lub uszkodzenie pliku stanu. |
| Transport | Po `304` pozostaje poprzedni termin ważności. `429`, `503` i timeout prowadzą do ponowienia odczytu zgodnie z ustawieniami | Użyj lokalnego stanowiska z `--kod-bledu` i porównaj odstępy w dzienniku. |
| Wyjście | Jeden cykl, poprawny sygnał oraz udokumentowane zakończenie | W C `make e2e` używa pliku PCM i atrapy PTT. Własny adapter zacznij od atrapy lub testera wejścia. |
| Tor urządzenia | Wymagany sygnał, czasy rzeczywiste i bezpieczny stan po awarii | Osobna próba uzgodniona przez właściciela. Zmierz wyjście, PTT i sprzętowy ogranicznik. [Próby odbiorowe KG PSP](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z10-TESTY-I-ODBIOR/) |

```sh
# W katalogu odbiornik/, w środowisku z cryptography
python3 -m unittest -v test_odbiornik_iot_feed.py

# W katalogu odbiornik-c/
make test
make asan
make e2e
make e2e-180

# W katalogu odbiornik-c/ na Linuksie z libasound2-dev
make clean
make ALSA=1 test
```

`make asan` buduje binaria z sanitizerami po czyszczeniu. Przed zmianą wariantu `ALSA` lub powrotem do zwykłej kompilacji uruchom `make clean`. `make e2e` wymaga, by `python3` w `PATH` miał dostęp do `cryptography`.

## Zrzuty z uruchomienia

Próby z 18.11.2026 przeprowadzono na lokalnym stanowisku `demo` dla commitu `2a7f78e`. Zrzuty pokazują zapis poleceń i ich rzeczywiste wyniki. W obserwacji żaden odbiornik nie uruchamia wyjścia. W teście E2E wyjściem jest plik PCM, a PTT rejestruje atrapa. [Instrukcja uruchomienia obu odbiorników](INTEGRACJA.md#4-uruchom-obie-implementacje-na-tym-samym-stanowisku)

### Python w obserwacji

`inicjalizuj` zapisuje stan, `sprawdz` potwierdza podpis, a `uruchom --raz` zapisuje decyzję `OBSERWACJA` dla komendy testowej.

![Konsola odbiornika Python z poprawnym podpisem i wpisem OBSERWACJA](assets/zrzuty/python-obserwacja.png)

### C w obserwacji

Odbiornik C potwierdza podpis oraz kwalifikuje ten sam `iotCommandId`, korzystając z własnego pliku stanu.

![Konsola odbiornika C w symulacji z poprawnym podpisem i wpisem OBSERWACJA](assets/zrzuty/c-obserwacja.png)

### C z zapisem PCM

`make e2e` potwierdza jeden cykl, 16 000 zgodnych ramek i ciszę w prawym kanale. Wpis `Terminated: 15` dotyczy zatrzymania lokalnego serwera przez skrypt po zakończeniu próby.

![Wynik make e2e z 16 000 zgodnych ramek i zakończonym cyklem](assets/zrzuty/c-e2e.png)

## Wynik przeglądu kodu z 18.11.2026

| Zakres | Wynik |
|---|---|
| Python | 54 testy offline zaliczone na macOS. Dwa testy z publicznym serwerem są uruchamiane osobno. |
| C na macOS ARM64 | Po 226 asercji w przebiegach Clang, GCC i ASan/UBSan |
| C w maszynie Debian 13 ARM64 | 226 asercji po kompilacji z `ALSA=1`. Próba urządzenia ALSA `null` przeszła, a brak urządzenia dał błąd przed startem. |
| E2E C | Zaliczone na macOS i Debianie. Jeden cykl lokalny, 16 000 zgodnych ramek w lewym kanale, cichy prawy kanał, sekwencja PTT zarejestrowana przez atrapę. |
| Publiczne API | Polecenie `sprawdz` w obserwacji potwierdziło profil, bieżący klucz i podpis. |
| Wspólne stanowisko | Oba programy zakwalifikowały ten sam `iotCommandId` w trybie obserwacji, każdy z własnym plikiem stanu. |
| WAV | Oba pliki z publikacji PSP zgodne z manifestem. Po 1 440 000 ramek w szybkim zapisie C do pliku i porównaniu z niezależnym dekodowaniem. |
| Tor fizyczny | Próby LINE OUT, PTT i ogranicznika sprzętowego pozostają do wykonania na konkretnym urządzeniu. |

## Wynik ponownego sprawdzenia z 30 listopada 2026 r.

Punktem odniesienia jest `KGPSP/CAP_ALERT@61b6baebd0d199a9f69a885e0a5da8e8a89d6a67`. Sprawdzono dwa strumienie, `0.1/2026.1` i `0.2/2026.2`. Pierwotne ustalenia dotyczyły wersji odbiorników `1b09c266`. [Checklista odbiornika](https://github.com/KGPSP/CAP_ALERT/blob/61b6baebd0d199a9f69a885e0a5da8e8a89d6a67/docs/standards/iot/conformance-checklist.md) · [Raport poprzedniej wersji](https://github.com/KGPSP/plcap-iot-feed-reference/blob/1b09c26612fb8e9be2d4eea6b26cc9299f19b37c/WERYFIKACJA.md)

| Co sprawdzono | Wynik |
|---|---|
| Python na macOS ARM64 | 81 testów offline zaliczonych w każdym z dwóch przebiegów, Python 3.9.6 i 3.14.7. Dwa opcjonalne odczyty z publicznej usługi pominięto. |
| C na macOS ARM64 | 366 asercji w każdym przebiegu, Clang, GCC 16 oraz Clang z ASan/UBSan. Osobny test CLI sprawdził zachowanie poprzedniego stanu przy 503 i zajętej blokadzie. Krótka próba przez lokalny serwer dała jeden cykl i komplet 16 000 ramek PCM. |
| Producent CAP_ALERT | 87 testów jednostkowych klienta i generatora oraz 15 testów integracyjnych feedu odwołania na osobnej bazie PostgreSQL 16.16. Zaliczono też cztery wybrane testy domeny, trasy operatora i audytu. W dodatkowej próbie oryginalna usługa domenowa CAP_ALERT opublikowała Cancel i zapisała jedną jawną decyzję powiązaną z pierwotnym alarmem. Użyto uprawnionego operatora testowego. Przy wyłączonej funkcji rzeczywisty handler zwrócił podpisany feed 0.2 bez ALL_CLEAR. Po włączeniu funkcji obaj odbiorcy przez lokalny HTTP rozpoznali identyfikator tej samej decyzji. Profil 0.1 pominął odwołanie, a warunkowy GET zwrócił 304. W chwili wejścia do atrapy wyjścia Python miał już na dysku ID, sekwencję i ETag tej rzeczywistej decyzji. [Test producenta](https://github.com/KGPSP/CAP_ALERT/blob/61b6baebd0d199a9f69a885e0a5da8e8a89d6a67/tests/integration/iot-all-clear-feed.test.ts) |
| Adresowanie i ważność | Błędny podpis wygrywa z błędem metadanych. Obcy TERC i status ćwiczebny nie anulują lokalnego START. Wygasła podczas GET koperta pozostawia poprzedni kursor. Przed wyjściem odbiornik sprawdza jeszcze TTL i obie granice okna. |
| Stan i przerwy w pracy | Sekwencja, ETag i ID całej zakwalifikowanej partii są zapisywane przed wywołaniem adaptera. Brak historii powoduje odmowę normalnego startu. Sprawdzono zachowanie po restarcie, oddzielenie strumieni, limity historii 0.2, jednorazowość ID po upływie retencji oraz ponowienia 429 i 503. |
| Zbieg poleceń | Na zegarze testowym świeże podpisane kopie potwierdzały oczekujące ALL_CLEAR w czasie 180-sekundowego START. Po zwolnieniu toru nastąpiło jedno odwołanie w pierwotnym oknie 300 s. Testy obejmują również wygaśnięcie, obcą adresację oraz ciche anulowanie oczekującego START. |
| Wyjście | Oba odbiorniki blokują kolejne starty przy niepotwierdzonym wyłączeniu. W C atrapa sprawdza częściowy błąd ON, nieudany OFF i spóźnione potwierdzenie OFF. Kontrola pakietu wymaga obu funkcji. |

### Próba obu sygnałów przez 180 s

`make -C odbiornik-c e2e-180` uruchamia cztery niezależne odbiorniki na loopbacku. Wszystkie adaptery zapisują wyłącznie pliki. W Pythonie próba mierzy czas od wywołania właściwego programu do STOP. W C obejmuje także odczyt WAV, PTT, czas przed i po odtwarzaniu oraz porównanie wszystkich próbek wyjściowych. Po restarcie test sprawdza dziennik atrapy pod kątem drugiego wywołania. [Kod próby](testy/proba_180s.py)

W osobnym przebiegu koperty utworzyły oryginalne funkcje producenta `buildIotFeed`, `buildAllClearCommand` i `signIotFeed` z kluczem demo. Do wersji C podano oba WAV opublikowane przez KP PSP w Iławie. Ich rozmiary i SHA-256 zgadzały się z manifestem `syreny_v20250528`. PCM z każdego pełnego cyklu porównano bajt po bajcie z niezależnie zdekodowanym mono S16LE. Czas trwania sygnału w PCM wynosił 180,000 s. Czasy na atrapie obejmują również pracę adaptera oraz w C czasy Tpre i Tpost. [Źródło WAV](ZRODLA.md#wav-i-pochodzenie-pakietu) · [Manifest](odbiornik-c/pakiety/syreny_v20250528/manifest.json)

| Odbiornik i polecenie | Czas na atrapie | Wynik cyklu | Ślad wyjściowy |
|---|---:|---|---|
| Python START | 180,100 s | Jedno wywołanie programu alarmu modulowanego i jeden STOP | Dziennik atrapy z ID i kodem sygnału |
| Python ALL_CLEAR | 180,097 s | Jedno wywołanie programu odwołania i jeden STOP, również bez wcześniejszego START | Dziennik atrapy z ID i kodem sygnału |
| C START | 180,335 s | 1 440 000 z 1 440 000 ramek | SHA-256 PCM `258c44cabcbf82ffe6412ec3fc05dac8b6c1d6e4ee90483f7347ca7afa776eb3` |
| C ALL_CLEAR | 180,377 s | 1 440 000 z 1 440 000 ramek | SHA-256 PCM `1edf8c5e5f2a54bb2ead01f9469b99b453e356ace94fb1c8f67d6565374c4d90` |

Każdy z czterech odbiorników po ponownym uruchomieniu zachował pojedynczą emisję. Poziom i przebieg sygnału na fizycznym LINE OUT, faktyczne styki PTT i działanie sprzętowego ogranicznika wymagają pomiaru na urządzeniu. Stan funkcji ALL_CLEAR w instalacji produkcyjnej nie był przedmiotem tych prób.
