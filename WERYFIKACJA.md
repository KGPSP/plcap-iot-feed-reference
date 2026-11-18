# Próby integracyjne i otwarte usterki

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

## Co wymaga poprawy przed wdrożeniem

| Obszar | Zachowanie przykładowego kodu | Co wykazać po poprawce |
|---|---|---|
| Ważność po pobraniu | C używa czasu sprzed żądania i przyjął podpisany pusty feed dostarczony po terminie. Python w `Odbiornik.jeden_cykl` również przekazuje czas sprzed żądania do kwalifikacji. | Odrzucenie odpowiedzi wygasłej przed oceną i kontrola okna przed faktycznym startem. |
| PTT po błędzie `ON` w C | Gdy program zmienił stan atrapy na `ON` i zwrócił błąd, cykl wycofał audio i pominął wywołanie `OFF`. | Próba przywrócenia stanu bezpiecznego również po częściowym załączeniu. Osobny dowód działania ogranicznika sprzętowego. |
| Limit PTT w C | Przy wolnym `OFF` atrapa pozostawała włączona przez 1467 ms przy limicie 800 ms. Wynik cyklu sygnalizował sukces. | Próba wolnego lub niedostępnego adaptera, z pomiarem stanu wyjścia i właściwym wynikiem. |
| Kompletność pakietu w C | `pakiet` sprawdza wpisy obecne w manifeście. Zwrócił `0` dla pakietu bez `ALARM` oraz dla pakietu bez `ODWOLANIE`. | Jawne sprawdzenie wymaganych funkcji przed odbiorem pakietu. |
| Tryb plikowy w czasie rzeczywistym w C | Na macOS watchdog po 181 s przerwał zapis pliku nominalnie 180-sekundowego. Próba z tolerancją 5 s zapisała komplet po 183,13 s. | Pomiar stabilnego tempa odtwarzania. Osobno sprawdź zachowanie ALSA na docelowej karcie. |

Pierwsza próba `make e2e` na macOS zakończyła się brakiem `START_CYKLU`. Stanowisko może zmienić listę poleceń w tym samym pięciosekundowym oknie sekwencji. Odbiornik odrzuca kopię o zapisanej już sekwencji. Po pojawieniu się nowszej sekwencji powtórka przeszła. [Wspólna próba obu odbiorników](INTEGRACJA.md#4-uruchom-obie-implementacje-na-tym-samym-stanowisku) czeka na zmianę okna.
