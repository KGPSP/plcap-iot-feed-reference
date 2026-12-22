# Odbiornik IoT Feed w C dla sterownika syreny elektronicznej (wariant A)

Odbiornik w C pokazuje, jak połączyć klienta publicznego IoT Feed z lokalnym odtwarzaniem WAV przez LINE OUT i nadzorem PTT. Reguły odbioru odpowiadają [wersji Python](../odbiornik/README.md). [Przewodnik integracji](../INTEGRACJA.md) opisuje kontrakt, [Źródła](../ZRODLA.md) podają pochodzenie danych, a [Weryfikacja](../WERYFIKACJA.md) zawiera wyniki prób oprogramowania oraz zakres pomiarów sprzętowych.

| | |
|---|---|
| Język | C11 + POSIX (Linux; kompiluje się też na macOS) |
| Zależności | libcurl, OpenSSL 1.1.1+ (libcrypto), ALSA (`libasound`) dla wyjścia audio |
| Wersja | 1.2.0, konfiguracja do obserwacji alarm.gov.pl |
| Testy | Testy jednostkowe i integracyjne (`make test`), ASan/UBSan (`make asan`), koniec do końca ze stanowiskiem testowym (`make e2e`) |

## 1. Jak to działa

```mermaid
flowchart LR
    O["Odbiornik"] -- "Cykliczny GET przez HTTPS" --> F["Publiczny IoT Feed"]
    F -- "Podpisany JSON" --> O
    O -- "fork: zlecenie ALARM lub ODWOLANIE" --> N["nadzorca cyklu<br/>(proces)"]
    N -- "fork" --> P["odtwarzacz<br/>(proces)"]
    N -- "program PTT" --> R["przekaźnik PTT"]
    P -- "ALSA S16" --> L["LINE OUT CH1"]
    L --> A["wzmacniacz / sterownik syreny<br/>(np. PC-550A Z18 MIC)"]
    R --> A
    N -. "wynik: cykle/&lt;id&gt;.json" .-> O
```

1. **Odbiornik** pobiera feed, sprawdza podpis, czas, sekwencję i TERC. Decyzję zapisuje trwale, a potem zleca funkcję `ALARM` lub `ODWOLANIE`. Ścieżka WAV pochodzi z lokalnego manifestu. [Reguły klienta](../INTEGRACJA.md#3-przenieś-reguły-do-własnego-klienta)
2. **Nadzorca cyklu** to osobny proces, niezależny od odbiornika. Awaria, restart albo zatrzymanie usługi nie przerywają rozpoczętego sygnału (`KillMode=process`).
3. **Odtwarzacz** to kolejny proces. Otwiera wyjście audio i podaje ciszę, a po poleceniu startu odtwarza cały plik.

Sekwencja jednego cyklu (AUDIO-08):

```
blokada toru -> sprawdzenie pliku (obecność, rozmiar, SHA-256, dekodowanie, manifest, 180 s +/- 5 %)
-> odtwarzacz gotowy, wyjście otwarte i wyciszone
-> PTT ON -> Tpre -> kontrola ważności komendy (actionNotAfter)
-> AUDIO START -> cały plik (bez zapętlania i skracania)
-> AUDIO STOP -> Tpost -> PTT OFF -> wynik do cykle/<id>.json i dziennika
```

### Nadzór i limity (FUN-06, FUN-07, AUDIO-09)

| Sytuacja | Zachowanie |
|---|---|
| Błąd pliku albo otwarcia odtwarzacza | Odbiornik kończy próbę przed PTT i audio. Wynik `blad_przed_startem` zawiera przyczynę, np. `brak_pliku`, `suma_niezgodna`, `parametry_niezgodne` albo `blad_odtwarzacza`. |
| Błąd adaptera PTT | Próba załączenia jest zapisywana na dysku przed ON. Po błędzie adaptera nadzorca wywołuje OFF. Brak potwierdzenia OFF blokuje następny cykl do przywrócenia bezpiecznego stanu. |
| Komenda wygasła w czasie Tpre | brak audio, PTT OFF, wynik `wygasla_w_przygotowaniu` |
| Odtwarzacz zawieszony | po czasie pliku + tolerancji od AUDIO START nadzorca kończy go `SIGKILL`; potem Tpost i PTT OFF, wynik `przerwany` (`limit_audio`) |
| Limit PTT | Nadzorca wyznacza termin audio z budżetu `Tpre + czas pliku + Tpost + tolerancja`. Program PTT ma własny timeout, więc fizyczny czas załączenia wymaga osobnego limitu. Po spóźnionym potwierdzeniu OFF wynik cyklu wskazuje przekroczenie limitu. |
| `SIGTERM` do nadzorcy | kontrolowane przerwanie: stop odtwarzacza, PTT OFF, wynik `przerwany` (`przerwano_na_polecenie`) |
| Awaria odbiornika w trakcie cyklu | cykl trwa dalej; po restarcie odbiornik odbiera wynik z `cykle/`, a do końca cyklu tor jest zajęty i nowe starty są blokowane |
| Restart odbiornika bez wyniku i przy wolnym torze | `wynik_nieznany` i brak ponownej emisji; PTT OFF jako stan bezpieczny |
| Awaria nadzorcy po PTT ON | **wymagany sprzętowy ogranicznik czasu PTT albo wzmacniacza.** Odtwarzacz sam kończy się po końcu pliku, ale stanu przekaźnika nikt już nie zwolni |

Plik nigdy nie jest zastępowany innym sygnałem, generatorem ani zapętlonym krótszym plikiem (AUDIO-05). Brak poprawnego pliku dla którejkolwiek z dwóch funkcji wyłącza gotowość pakietu. Odbiornik zapisuje wtedy decyzję `funkcja_niegotowa` i wpis `zdarzenie=GOTOWOSC ... stan=NIE` (AUDIO-04).

## 2. Pakiet plików WAV

Pakiet to katalog z plikami i `manifest.json`. [Przykładowy manifest `syreny_v20250528`](pakiety/syreny_v20250528/manifest.json) identyfikuje dwa pliki użyte w próbach. [Źródła](../ZRODLA.md) podają linki do WAV i sposób potwierdzenia pakietu dla wdrożenia.

| Funkcja | Plik | SHA-256 | Format | Czas |
|---|---|---|---|---|
| `ALARM` | `1_alarm_ludnosci.wav` | `1b5f5ef4…63dcfa` | float32, 8 kHz, 2 kanały (zgodne) | 180,00 s |
| `ODWOLANIE` | `4_odwolanie_alarmu.wav` | `4049bb37…7df63` | float32, 8 kHz, mono | 180,00 s |

`START` zleca plik `ALARM`. W profilu `0.2` podpisana decyzja `ALL_CLEAR` zleca plik `ODWOLANIE`. W obu profilach `CANCEL_PENDING` działa bez dźwięku. Polecenie `pakiet` sprawdza obecność i integralność obu pozycji.

Dekoder przyjmuje PCM 8/16/24/32 bit, float 32/64 bit i `WAVE_FORMAT_EXTENSIBLE`, 1–2 kanały. Sygnał miesza do mono i zapisuje jako S16 na wybrany kanał LINE OUT (`kanal`: `lewy` = CH1, `prawy`, `oba`). Poziom (`poziom_db`) może tylko tłumić (AUDIO-07).

### Wynik analizy plików (17.11.2026)

Plik `1_alarm_ludnosci.wav` przeszedł pełny cykl z wyjściem do pliku. Wszystkie 1 440 000 ramek LINE OUT są identyczne z niezależnym dekodowaniem w Pythonie (numpy): różnica 0, kanał prawy cichy.

Analiza zawartości (`odbiornik-iot-feed analizuj`, częstotliwość podstawowa z FFT w oknach 100 ms) różni się od karty referencyjnej w wytycznych:

| Plik | Karta referencyjna | Rzeczywista zawartość |
|---|---|---|
| wszystkie | WAV PCM 16-bit mono | IEEE float 32-bit; `1_alarm_ludnosci.wav` stereo (kanały zgodne) |
| `1_alarm_ludnosci.wav` | modulowany, okres ~5 s, pasmo ok. 350–900 Hz | modulowany, okres ok. 12,6 s, pasmo 585–841 Hz (5–95 %) |
| `4_odwolanie_alarmu.wav` | ciągły ~600 Hz (550–650 Hz) | ciągły, mediana 839 Hz, rozbieg na początku |
| `3_alarm_cwiczebny.wav` | ciągły ~600 Hz | ciągły, mediana 839 Hz |
| `2_alarm_osp.wav` | 3 bloki przebiegu i 30 s ciszy | ton ok. 839 Hz z przerwami (21 % ciszy) |

W plikach widać rozbieg ok. 2 s do ok. 840 Hz. Przed odbiorem potwierdź z Operatorem wydanie pakietu oraz obowiązującą kartę referencyjną. `pakiet` porównuje pliki z lokalnym manifestem, a `analizuj` pomaga sprawdzić ich zawartość.

## 3. Budowa i instalacja (Debian, Raspberry Pi OS)

Do lokalnej próby wykonaj `make test`. Na macOS potrzebujesz narzędzi wiersza poleceń Xcode i OpenSSL 3 z Homebrew. Na Linuksie do próby ALSA dodaj `libasound2-dev` i zbuduj przez `make ALSA=1 test`. [Scenariusz integracyjny](../INTEGRACJA.md#4-uruchom-obie-implementacje-na-tym-samym-stanowisku) korzysta z symulacji i działa w obu systemach.

Po kompilacji polecenie `./odbiornik-iot-feed sprawdz -k konfiguracja.przyklad.json` sprawdzi połączenie z alarm.gov.pl. Przykład pracuje w obserwacji z wyjściem `symulacja`. Do tego odczytu wystarczy wersja bez ALSA i plików WAV.

Poniższe polecenia dotyczą nowej instalacji w katalogu `odbiornik-c/`. Przy aktualizacji zachowaj własną konfigurację, klucze i stan. [Przejście z instalacji testowej](../INTEGRACJA.md#konfiguracja-dla-produkcji)

```sh
sudo apt install build-essential libcurl4-openssl-dev libssl-dev libasound2-dev ca-certificates
make clean
make ALSA=1
sudo install -m 0755 odbiornik-iot-feed /usr/local/bin/
sudo useradd --system --home /var/lib/odbiornik-iot-feed --shell /usr/sbin/nologin --groups audio odbiornik
sudo install -d -o odbiornik -g odbiornik -m 0750 /var/lib/odbiornik-iot-feed
sudo install -d -m 0755 /etc/odbiornik-iot-feed/klucze
sudo install -m 0644 klucze/plcap-iot-gov-2026-01.pem /etc/odbiornik-iot-feed/klucze/
sudo install -m 0644 konfiguracja.przyklad.json /etc/odbiornik-iot-feed/konfiguracja.json
sudo install -m 0644 systemd/odbiornik-iot-feed.service /etc/systemd/system/
sudo systemctl daemon-reload
```

Po wpisaniu właściwego TERC sprawdź odczyt na koncie usługi. Inicjalizację wykonaj tylko przy pierwszym uruchomieniu.

```sh
konf=/etc/odbiornik-iot-feed/konfiguracja.json
sudo -u odbiornik /usr/local/bin/odbiornik-iot-feed sprawdz -k "$konf" &&
sudo -u odbiornik /usr/local/bin/odbiornik-iot-feed inicjalizuj -k "$konf" &&
sudo systemctl start odbiornik-iot-feed.service
sudo journalctl -u odbiornik-iot-feed.service -n 30 --no-pager
```

## 4. Konfiguracja

Wspólne pola opisuje [konfiguracja integracji](../INTEGRACJA.md#1-przygotuj-dane-dla-konkretnego-urządzenia). Parser C przyjmuje liczby całkowite. Blok `_wyjscie_dla_audio` jest nieaktywnym szablonem. Przy przygotowaniu odłączonego stanowiska przenieś jego zawartość do `wyjscie`, dopasuj parametry i umieść zatwierdzone WAV wraz z manifestem w katalogu wskazanym przez `pakiet`. Sprawdź je przez `pakiet -k KONF`. Polecenie `odtworz` steruje wyjściem lokalnie nawet w trybie obserwacji. Opcja `--bez-ptt` pozostawia aktywny tor audio. Parametry sekcji `wyjscie` dla toru audio podaje tabela.

| Pole | Przykład | Znaczenie |
|---|---|---|
| `typ` | `audio` | `audio` albo `symulacja` (tylko dziennik) |
| `pakiet` | `/opt/soia/syreny_v20250528/manifest.json` | manifest zatwierdzonego pakietu |
| `audio.backend` | `alsa` | `alsa` (LINE OUT) albo `plik` (surowe S16LE: testy i odsłuch bez emisji) |
| `audio.urzadzenie` | `default`, `plughw:0,0` | nazwa urządzenia ALSA; dla `plik` ścieżka |
| `audio.kanaly`, `audio.kanal` | `2`, `lewy` | liczba kanałów wyjścia i kanał sygnału (CH1 = lewy; AUDIO-07: nie zwierać CH1 z CH2) |
| `audio.poziom_db` | `0` | od -60 do 0 dB |
| `audio.bufor_ms` | `200` | bufor ALSA |
| `ptt.typ` | `polecenie` | `polecenie` (program `wlacz`/`wylacz`, kod 0 = sukces, `timeout_s`) albo `brak` |
| `tpre_ms`, `tpost_ms` | `500` | ustalone pomiarowo dla toru audio/PTT (instrukcja SS100–PC-550A); nie wliczają się do 180 s |
| `tolerancja_ms` | `1000` | zapas limitu audio i PTT ponad czas pliku |

Program PTT dostaje zmienne `IOT_COMMAND_ID` i `IOT_FUNKCJA`. Przykład dla przekaźnika na GPIO jest w [`../odbiornik/przyklady/syrena-przekaznik.sh`](../odbiornik/przyklady/syrena-przekaznik.sh). Szablon nie był sprawdzany na sprzęcie.

## 5. Polecenia

| Polecenie | Do czego |
|---|---|
| `klucz [--serwer URL] [--zapisz-do KATALOG]` | klucze publiczne z odciskami; wycofane są oznaczone |
| `sprawdz -k KONF` | IOT-01, odczyt profilu, słownika, klucza i feedu oraz kontrola zegara i podpisu |
| `pakiet -k KONF` | Kontrola plików wymienionych w manifeście i analiza zawartości |
| `analizuj PLIK.wav` | format, czas, poziomy, struktura (modulowany/ciągły, pasmo, okres) |
| `weryfikuj FEED.json KLUCZ.pem` | IOT-02 w terenie: podpis zapisanego feedu |
| `inicjalizuj -k KONF [--wymus]` | pierwsza inicjalizacja stanu; komendy zastane nie zostaną wykonane |
| `odtworz -k KONF ALARM\|ODWOLANIE [--bez-ptt] --potwierdzam` | cykl lokalny: test odsłuchowy (§ 6 wytycznych) albo nadanie odwołania alarmu własnymi środkami Organu |
| `uruchom -k KONF [--raz]` | praca ciągła |

Wynik `pakiet` na plikach z publikacji PSP (17.11.2026):

```
[ OK ] ALARM -> 1_alarm_ludnosci.wav (rozmiar, SHA-256, dekodowanie, parametry, czas zgodne)
       format float32, 8000 Hz, 2 kan.; czas 180.00 s; szczyt -1.5 dBFS; RMS -12.7 dBFS; cisza 1 %; kanały zgodne
       struktura: MODULOWANY, pasmo 585-841 Hz, okres przebiegu 12.6 s
[ OK ] ODWOLANIE -> 4_odwolanie_alarmu.wav (rozmiar, SHA-256, dekodowanie, parametry, czas zgodne)
       format float32, 8000 Hz, 1 kan.; czas 180.00 s; szczyt -2.0 dBFS; RMS -10.0 dBFS; cisza 1 %
       struktura: CIĄGŁY, mediana 839 Hz (5-95 %: 707-841 Hz)
```

Dziennik cyklu (AUDIO-10) to jedna linia ze wszystkimi polami:

```
zdarzenie=CYKL_AUDIO komenda=… funkcja=ALARM wynik=wykonany_w_calosci przyczyna="-" plik=1_alarm_ludnosci.wav
sha256=1b5f5ef4… pakiet=syreny_v20250528 wyjscie=alsa:default kanal=lewy ptt=polecenie ptt_on=… audio_start=…
audio_stop=… ptt_off=… czas_audio_ms=… ramek=1440000/1440000
```

## 6. Weryfikacja

Wyniki po dodaniu profilu 0.2 i próby 180 s znajdują się w [raporcie integracyjnym](../WERYFIKACJA.md). Poniższa tabela opisuje wcześniejsze próby z 18 listopada 2026 r.

| Sprawdzenie | Wynik |
|---|---|
| `make test` (clang 21, macOS) | 226 asercji, 0 błędów |
| `make CC=gcc-16 test` (`-Wall -Wextra -Wpedantic -Werror`) | 0 ostrzeżeń, 226 asercji, 0 błędów |
| `make asan` (AddressSanitizer + UBSan, w tym 20 000 zniekształconych wejść JSON) | 0 błędów |
| Zapis kanoniczny złotego wektora i próbki z instalacji testowej `alarm.soia.info` | bajtowo zgodny z wersją Python (SHA-256 identyczne) |
| Podpis złotego wektora CAP_ALERT i próbki z alarm.soia.info | poprawny; modyfikacje odrzucone |
| `klucz` i `sprawdz` na żywym alarm.soia.info | wszystkie pozycje `[ OK ]` |
| Pełny cykl na oficjalnym `1_alarm_ludnosci.wav` | 1 440 000 ramek LINE OUT identycznych z dekodowaniem numpy |
| Prawdziwe procesy: sekwencja PTT/Tpre/audio/Tpost, zawieszony odtwarzacz (FIFO bez czytelnika), `SIGTERM`, tor zajęty, uszkodzony plik, wygaśnięcie w Tpre | zgodne z tabelą w rozdz. 1 |
| `make e2e` | Jedno odtworzenie do pliku, PTT w dzienniku atrapy `OFF ON OFF OFF` i 16 000 ramek zgodnych z wejściem. Drugie `OFF` po cyklu pochodzi ze startu kolejnego procesu odbiornika. |

18.11.2026 kompilacja z `ALSA=1` przeszła na Debianie 13 ARM64 z 226 asercjami. Urządzenie wirtualne `null` przyjęło próbkę audio. Pomiary fizycznego LINE OUT, Tpre/Tpost oraz PTT i ogranicznika czasu pozostają częścią prób na konkretnym zestawie. [Próby i otwarte usterki](../WERYFIKACJA.md)

## 7. Przenośność na mikrokontroler

| Warstwa | Pliki | Zależności |
|---|---|---|
| Rdzeń | `json`, `czas`, `terc`, `podpis`, `wav`, `pakiet`, `konfiguracja`, `stan`, `ocena`, `dziennik` | tylko biblioteka standardowa C11 |
| Platforma | `kryptografia_openssl`, `http_curl`, `audio_alsa`, `audio_plik`, `proces`, `cykl`, `odbiornik`, `main` | POSIX, OpenSSL, libcurl, ALSA |

Na 32-bitowym mikrokontrolerze (np. ESP32 z ESP-IDF) podmienia się `kryptografia.h` (mbedTLS albo Monocypher), `http.h` (klient HTTPS z TLS), `audio.h` (I2S/DAC) i nadzór cyklu: zamiast procesów zadanie RTOS z watchdogiem sprzętowym. Rdzeń kwalifikacji komend i jego testy zostają bez zmian. Plik WAV 180 s / 8 kHz w S16 mono zajmuje ok. 2,9 MB pamięci flash.

## 8. Mapa kodu

| Plik | Kiedy go czytać |
|---|---|
| [`main.c`](src/main.c) i [`konfiguracja.c`](src/konfiguracja.c) | Polecenia CLI, ustawienia punktu, odcisk klucza i wybór wyjścia. |
| [`http_curl.c`](src/http_curl.c) i [`odbiornik.c`](src/odbiornik.c) | Pobranie, ETag, odstępy po błędach, kolejność zapisu oraz zlecenie cyklu. |
| [`json.c`](src/json.c), [`podpis.c`](src/podpis.c) i [`kryptografia_openssl.c`](src/kryptografia_openssl.c) | Budowa kanonicznych bajtów, powiązanie `kid` z kluczem i sprawdzenie Ed25519. |
| [`ocena.c`](src/ocena.c), [`terc.c`](src/terc.c) i [`czas.c`](src/czas.c) | Kwalifikacja `START`, anulowanie i rozpoznanie czasu oraz obszaru. |
| [`stan.c`](src/stan.c) | Historia komend, atomowa wymiana pliku stanu i retencja. |
| [`pakiet.c`](src/pakiet.c), [`wav.c`](src/wav.c), [`cykl.c`](src/cykl.c) | Kontrola lokalnego zasobu, dekodowanie, nadzór audio oraz PTT. |
| [`audio_alsa.c`](src/audio_alsa.c), [`audio_plik.c`](src/audio_plik.c), [`proces.c`](src/proces.c) | Implementacja wyjścia dla docelowej platformy i adapter PTT. |
