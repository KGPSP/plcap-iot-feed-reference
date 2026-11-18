# Modernizacja istniejącego sterownika

Zacznij od modelu i rewizji urządzenia, instrukcji producenta oraz schematu aktualnego toru. Ustal, który element dziś generuje sygnał, jak przyjmuje zlecenie i co kończy alarm po awarii. To wyznacza miejsce odbiornika IoT Feed oraz zakres zmian.

## Wybór sposobu podłączenia

```mermaid
flowchart TD
    DTR["Sprawdź DTR, wersję sprzętu i dostępne wejścia"] --> P{"Aplikację można zmienić przy użyciu wspieranego SDK?"}
    P -->|Tak| FW["Dodaj klienta feedu do aplikacji sterownika"]
    P -->|Brak SDK| L{"Sterownik ma udokumentowane wejście lub API?"}
    L -->|Lokalne wywołanie gotowego cyklu| G["Uruchom odbiornik obok sterownika i użyj adaptera lokalnego"]
    L -->|Wejście audio i PTT| A["Dodaj odbiornik z lokalnym WAV i nadzorem audio/PTT"]
    L -->|Brak wspieranego interfejsu| M["Uzgodnij adapter producenta lub wymianę urządzenia"]
    FW --> T["Próba na stanowisku, potem odbiór konkretnego toru"]
    G --> T
    A --> T
    M --> T
```

| Urządzenie | Zmiana w integracji | Sposób sprawdzenia |
|---|---|---|
| Sterownik z dostępnym SDK lub kodem aplikacji | Umieść transport, podpis, kwalifikację i trwały stan w aplikacji. Przekaż wynik do istniejącej funkcji alarmu przez jej udokumentowany interfejs. | Porównaj decyzje własnego klienta z wektorami i testami odbiorników. Sprawdź odczyt stanu po restarcie i aktualizacji. |
| Zamknięty sterownik z lokalnym wejściem wyzwalającym | Uruchom odbiornik na osobnym komputerze, a wejście obsłuż adapterem dobranym do DTR. Gdy sterownik odmierza cykl po impulsie, odbiornik zleca jeden impuls. Dla wejścia podtrzymywanego ustal zachowanie w przypadku utraty sterowania. | Sprawdź na testerze wejścia, czy jedno zlecenie daje jeden cykl. Zmierz czasy i zachowanie przy utracie zasilania i odłączeniu adaptera. |
| Syrena elektroniczna lub wzmacniacz z wejściem audio i PTT | Odbiornik odtwarza lokalny WAV. PTT otwiera tor na czas cyklu. Wybierz wejście, poziom, kanał i czasy `Tpre`/`Tpost` według DTR i pomiarów. | Zweryfikuj pakiet, przebieg audio i sekwencję PTT na obciążeniu testowym. Sprawdź sprzętowy ogranicznik oraz zachowanie po błędzie załączenia lub zwolnienia. |
| Urządzenie z lokalnym, udokumentowanym API | Adapter wywołuje konkretną lokalną funkcję dopuszczoną przez producenta. Ustal, co oznaczają przyjęcie zlecenia, start i zakończenie oraz jak odczytać stan po utracie odpowiedzi. | Na symulatorze API sprawdź duplikat, timeout i restart. Powtórz na stanowisku producenta przed odbiorem. |

Przy wspólnym torze zinwentaryzuj też dotychczasowe kanały, na przykład pulpit, radio i SMS. Uzgodnij z właścicielem sposób rozstrzygania zbiegu sygnałów. Odbiornik powinien móc ustalić, czy tor jest wolny, a test musi objąć jednoczesne przyjście poleceń z różnych kanałów. [Profile i wykonanie w wytycznych KG PSP](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z5-PROFILE-STEROWNIKA/)

## Podział prac na moduły

1. **Transport.** Zachowaj cykliczny `GET`, HTTPS i obsługę odpowiedzi zgodnie z [profilem](INTEGRACJA.md#3-przenieś-reguły-do-własnego-klienta). Na RTOS użyj biblioteki TLS i zegara UTC zapewnionych przez platformę. Zweryfikuj wymagane certyfikaty CA i działanie po utracie synchronizacji czasu.
2. **Zaufanie i decyzja.** Zaimplementuj zgodną serializację JSON, Ed25519 oraz dobór klucza po `kid`. Przenieś reguły TERC, czasu, sekwencji i anulowania wprost z uzgodnionej wersji kontraktu. Sprawdź je na wektorach przed podłączeniem wyjścia.
3. **Trwały stan.** Przechowuj sekwencję i historię poza pamięcią ulotną. Dla flash/NVRAM dobierz mechanizm odporny na zerwanie zapisu i przetestuj utratę zasilania podczas zapisu. Przed uruchomieniem toru potwierdź zapis decyzji o pojedynczej próbie dla `iotCommandId`.
4. **Adapter.** W Pythonie miejscem podłączenia jest `WyjsciePolecenie` oraz lokalne tablice argumentów `start`/`stop`. W C funkcję odtwarzania wybiera `ocena_funkcja`, a `cykl_wykonaj` nadzoruje WAV oraz PTT. Na mikrokontrolerze zastąp procesy POSIX mechanizmem właściwym dla RTOS i użyj udokumentowanej warstwy audio lub wejścia urządzenia. [Kod Python](odbiornik/odbiornik_iot_feed.py) · [Cykl C](odbiornik-c/src/cykl.c)
5. **Obsługa i diagnostyka.** Dziennik ma pozwalać powiązać sekwencję feedu, `iotCommandId`, decyzję, wyjście i wynik. Osoba utrzymująca instalację potrzebuje również instrukcji rotacji klucza, odzyskania stanu i przełączenia w obserwację.

## Kolejność prób modernizowanego punktu

```mermaid
flowchart LR
    I["Identyfikacja wejścia i karta punktu"] --> O["Odczyt i obserwacja bez sterowania"]
    O --> L["Stanowisko lokalne z atrapą wyjścia"]
    L --> T["Pomiar na torze testowym"]
    T --> K{"Kryteria projektu i próby odbiorowe spełnione?"}
    K -->|Tak| Z["Odbiór i decyzja właściciela o włączeniu wykonania"]
    K -->|Usterka| N["Usunięcie usterki i ponowienie prób"]
    N --> L
```

Załóż kartę punktu z modelem i wersją firmware, TERC, wersjami kontraktu, zatwierdzonym odciskiem, typem i parametrami wejścia oraz wykazem współpracujących kanałów. Dopisz wyniki prób, daty, wersję programu i osoby odpowiedzialne. Dla toru WAV zapisz wydanie i sumy plików, wyniki pomiarów, czasy PTT oraz zachowanie ogranicznika sprzętowego.

Próby zacznij w obserwacji, a w laboratorium użyj sygnału testowego i atrapy. Na torze testowym zmierz wyjście niezależnym sposobem. Osobno sprawdź restart, awarię nadzorcy, błędy PTT, utratę sieci i działanie pozostałych kanałów. Próbę z emisją na obiekcie prowadź według uzgodnionej procedury odbiorowej. [Plan prób](WERYFIKACJA.md) · [Katalog zasobów](ZRODLA.md)
