# Odbiornik publicznego IoT Feed PL-CAP

Przykładowe odbiorniki w Pythonie i C dla wykonawców integrujących syrenę z publicznym profilem `PL-CAP-DIST-IOT` w wariancie A. Odbiornik przy syrenie pobiera podpisany feed, sprawdza klucz i TERC, zapisuje decyzję i przekazuje zlecenie do lokalnego adaptera.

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
| Zrzuty z pracy odbiorników i testu E2E | [Zrzuty z uruchomienia](WERYFIKACJA.md#zrzuty-z-uruchomienia) |

Publiczny profil umożliwia odbiór polecenia alarmu i anulowanie oczekującego startu. Dźwięk odwołania wymaga osobnej funkcji lokalnej. Dziennik punktu zapisuje wynik obsługi komendy.

Próbę rozpocznij od stanowiska `demo`, w obserwacji i z symulacją wyjścia. Przed pracą na urządzeniu usuń usterki z [listy weryfikacyjnej](WERYFIKACJA.md#co-wymaga-poprawy-przed-wdrożeniem) i wykonaj odbiór konkretnego toru z właścicielem instalacji.

## Testy w repozytorium

GitHub Actions uruchamia testy odbiornika Python oraz buduje i testuje wersję C z ALSA na Linuksie. Zależności lokalne i próby E2E opisują instrukcje obu wersji. W zgłoszeniu błędu podaj wersję klienta, środowisko, scenariusz i wynik z dziennika.
