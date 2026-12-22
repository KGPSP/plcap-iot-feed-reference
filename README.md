# Odbiorniki IoT Feed dla alarm.gov.pl

Wersja 1.2.0 zawiera dwie implementacje referencyjne dla wykonawców. [Python](odbiornik/README.md) współpracuje z lokalnym sterownikiem przez programy sterujące. [C11](odbiornik-c/README.md) obsługuje pliki WAV, wyjście audio ALSA i PTT. Oba programy pobierają podpisane dane z [alarm.gov.pl](https://alarm.gov.pl) i weryfikują je na urządzeniu.

[Dokumentacja operatora](https://alarm.gov.pl/dokumentacja/iot-feed) opisuje protokół. Programy wysyłają wyłącznie żądania GET do API. Domyślna konfiguracja korzysta z [profilu 0.1](https://alarm.gov.pl/api/v1/iot/profile) i [feedu 0.1](https://alarm.gov.pl/api/v1/iot/feed). Dostępny jest również [feed 0.2](https://alarm.gov.pl/api/v1/iot/0.2/feed). Każdy profil ma własną sekwencję i ETag.

## Pierwsze połączenie bez sprzętu

Uruchom polecenia w głównym katalogu repozytorium na Linuksie lub macOS. Wymagania obejmują Python 3.9+, kompilator C11, make, libcurl, OpenSSL i zaufane certyfikaty CA. Na Debianie zainstaluj `python3-venv build-essential libcurl4-openssl-dev libssl-dev ca-certificates`. Na macOS Makefile wykrywa OpenSSL 3 z Homebrew.

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r odbiornik/requirements.txt
make -C odbiornik-c
.venv/bin/python testy/sprawdz_produkcje.py
```

[Próba produkcyjna](testy/sprawdz_produkcje.py) sprawdza **Python i C w obu profilach**. Każdy klient pobiera metadane, sprawdza zegar, klucz i podpis, tworzy oddzielny tymczasowy stan i po 30 sekundach sprawdza postęp sekwencji oraz zmianę ETag. Próba wymaga czterech poprawnych wyników. Po zakończeniu usuwa katalog tymczasowy. [Wyniki i zakres sprawdzenia](WERYFIKACJA.md)

Do krótkiej diagnostyki jednego klienta wystarczy odpowiednie polecenie. Oba przykłady używają `tryb=obserwacja` oraz `wyjscie.typ=symulacja`. Diagnostyka `sprawdz` nie zapisuje stanu.

```sh
.venv/bin/python odbiornik/odbiornik_iot_feed.py sprawdz -k odbiornik/konfiguracja.przyklad.json
odbiornik-c/odbiornik-iot-feed sprawdz -k odbiornik-c/konfiguracja.przyklad.json
```

Wynik `activeCommands=0` oznacza, że w pobranej kopii nie ma komend wykonawczych. Zdarzenia z `eventWindow` służą wyłącznie do diagnostyki. Udany odczyt potwierdza komunikację i weryfikację danych. Działanie fizycznej syreny wymaga osobnego pomiaru.

## Przygotowanie punktu alarmowego

Przed użyciem na urządzeniu ustaw TERC punktu zamiast przykładowego Białegostoku, potwierdź klucz i odcisk niezależnym kanałem u Operatora oraz przygotuj własny stan. Zmiana domeny wymaga oddzielenia historii testowej od produkcji. Po odbiorze toru uruchom na nim tylko jedną implementację w trybie wykonania. [Konfiguracja dla produkcji](INTEGRACJA.md#konfiguracja-dla-produkcji)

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

Domyślny profil `0.1/2026.1` obsługuje alarm modulowany i ciche anulowanie oczekującego startu. Oba odbiorniki obsługują również profil `0.2/2026.2`. W profilu 0.2 klient rozpoznaje osobne podpisane polecenie `ALL_CLEAR` dla lokalnej funkcji `ODWOLANIE` na 180 s. Publikacja tej komendy zależy od ustawień Operatora. Punkt może otrzymać odwołanie także wtedy, gdy pierwotny alarm ogłoszono innym kanałem.

Konfigurację strumienia i scenariusz odwołania opisuje [przewodnik integracji](INTEGRACJA.md#wybór-profilu-i-próba-odwołania). Polecenie `make -C odbiornik-c e2e-180` sprawdza oba sygnały w obu odbiornikach. Używa lokalnego HTTP, plików testowych i atrapy wyjścia. Wyniki pomiarów i zakres odbioru na sprzęcie podaje [weryfikacja](WERYFIKACJA.md).

## Testy w repozytorium

GitHub Actions sprawdza obie implementacje na Linuksie, w tym C z ALSA, lokalne próby HTTP oraz pełne cykle na atrapach. Odczyt produkcyjny uruchamia się osobno. Zależności lokalne i próby E2E opisują instrukcje obu wersji. W zgłoszeniu błędu podaj wersję klienta, środowisko, scenariusz i wynik z dziennika.
