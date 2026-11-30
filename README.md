# Odbiornik publicznego IoT Feed PL-CAP

Przykładowe odbiorniki w Pythonie i C dla wykonawców integrujących syrenę z publicznym profilem `PL-CAP-DIST-IOT` w wariancie A. Odbiornik przy syrenie pobiera podpisany feed, sprawdza klucz i TERC, zapisuje decyzję i przekazuje zlecenie do lokalnego adaptera.

**Adres testowy to `https://alarm.soia.info`. Docelowy adres produkcyjny to `https://alarm.gov.pl`.** Przykłady konfiguracji obu odbiorników służą do obserwacji instalacji testowej. Dla produkcji przygotuj osobną konfigurację z kluczem i odciskiem potwierdzonymi dla domeny `alarm.gov.pl` oraz osobnym plikiem stanu. [Konfiguracja dla produkcji](INTEGRACJA.md#konfiguracja-dla-produkcji)

```mermaid
flowchart LR
    F["Publiczny IoT Feed"]
    subgraph Punkt["Urządzenia w punkcie alarmowym"]
        O["Odbiornik Python albo C"]
        S[("Lokalny stan i dziennik")]
        W["Adapter wyjścia"]
        Y["Sterownik syreny"]
        O -->|Decyzja i wynik| S
        O -->|Zakwalifikowane zlecenie| W
        W --> Y
    end
    O -->|GET przez HTTPS| F
    F -->|Podpisany JSON| O
```

| Od czego zacząć | Dokument |
|---|---|
| Sprawdzenie profilu, klucza i pierwsze uruchomienie obu klientów | [Przewodnik integracji](INTEGRACJA.md) |
| Dobór wejścia i adaptacja istniejącego sterownika | [Modernizacja sterownika](MODERNIZACJA.md) |
| Publiczne API, źródło TERC, próbki podpisu i pliki WAV | [Katalog źródeł](ZRODLA.md) |
| Kod i podłączenie lokalnych poleceń `start` i `stop` | [Odbiornik w Pythonie](odbiornik/README.md) |
| Kod C11, lokalny WAV, ALSA i PTT | [Odbiornik w C](odbiornik-c/README.md) |
| Próby, wyniki i znane usterki | [Weryfikacja](WERYFIKACJA.md) |
| Odbiór jednego egzemplarza na wydzielonym stanowisku | [Protokół pomiaru LINE OUT, PTT i ogranicznika](PROTOKOL-ODBIORU-SPRZETOWEGO.md) |
| Zrzuty z pracy odbiorników i testu E2E | [Zrzuty z uruchomienia](WERYFIKACJA.md#zrzuty-z-uruchomienia) |

Domyślny profil `0.1/2026.1` obsługuje alarm modulowany i ciche anulowanie oczekującego startu. Oba odbiorniki obsługują również profil `0.2/2026.2`. W tym strumieniu osobne podpisane polecenie `ALL_CLEAR` uruchamia lokalną funkcję `ODWOLANIE` na 180 s. Punkt może otrzymać odwołanie także wtedy, gdy pierwotny alarm ogłoszono innym kanałem.

Konfigurację strumienia i scenariusz odwołania opisuje [przewodnik integracji](INTEGRACJA.md#wybór-profilu-i-próba-odwołania). Polecenie `make -C odbiornik-c e2e-180` sprawdza oba sygnały w obu odbiornikach. Używa lokalnego HTTP, plików testowych i atrapy wyjścia. Wyniki pomiarów i zakres odbioru na sprzęcie podaje [weryfikacja](WERYFIKACJA.md).

## Testy w repozytorium

GitHub Actions uruchamia testy odbiornika Python oraz buduje i testuje wersję C z ALSA na Linuksie. Zależności lokalne i próby E2E opisują instrukcje obu wersji. W zgłoszeniu błędu podaj wersję klienta, środowisko, scenariusz i wynik z dziennika.
