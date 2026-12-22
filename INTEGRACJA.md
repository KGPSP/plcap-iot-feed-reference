# Integracja z publicznym IoT Feed

Odbiornik działa lokalnie przy syrenie. Pobiera podpisany wykaz poleceń z serwera wskazanego w konfiguracji, kwalifikuje komendy i przekazuje decyzję do wyjścia dobranego do urządzenia. Przykłady wykonują odczyt z `https://alarm.gov.pl`. Do prób z komendami służy lokalne stanowisko `demo` z własnym kluczem. [Dokumentacja IoT Feed](https://alarm.gov.pl/dokumentacja/iot-feed)

| Warstwa | Co opisuje |
|---|---|
| CAP 1.2 | Format komunikatu ostrzegawczego, w tym status, typ wiadomości i obszar. [Standard OASIS](https://docs.oasis-open.org/emergency/cap/v1.2/CAP-v1.2-os.html) |
| PL-CAP | Polski profil komunikatu CAP. |
| `PL-CAP-DIST-IOT` | Profil dystrybucji poleceń do urządzeń. W tym przykładzie sterownik czyta JSON przez HTTPS i weryfikuje podpis Ed25519. [Metadane profilu 0.1](https://alarm.gov.pl/api/v1/iot/profile) |

Publiczny odczyt wykorzystuje `GET`. `eventWindow` daje kontekst, a wejściem do kwalifikacji wyjścia jest `activeCommands`. Potwierdzenie lokalnego wykonania zostaje w dzienniku urządzenia.

```mermaid
sequenceDiagram
    participant A as Odbiornik przy syrenie
    participant F as Publiczny IoT Feed
    participant S as Trwały stan lokalny
    participant W as Adapter wyjścia
    A->>F: GET feed, opcjonalnie If-None-Match
    alt HTTP 200 z nowym feedem
        F-->>A: Podpisany JSON i ETag
        A->>A: Podpis, tożsamość strumienia, czas i sekwencja
        A->>A: Kwalifikacja według klasy, TERC, typu i okna
        A->>S: Zapis decyzji z identyfikatorem komendy
        opt Tryb wykonania i wolne, gotowe wyjście
            A->>W: Zlecenie dozwolonej funkcji lokalnej
            W-->>A: Wynik wyjścia
            A->>S: Zapis wyniku
        end
    else HTTP 304
        F-->>A: Bez nowej treści
    else Błąd pobrania
        F-->>A: Status błędu albo timeout
        A->>A: Zapis błędu i odczekanie przed kolejnym GET
    end
```

## 1. Przygotuj dane dla konkretnego urządzenia

| Co jest potrzebne | Gdzie to znaleźć i gdzie wpisać |
|---|---|
| Adres i wersje | Adres bazowy w `serwer`. Wybór jednej pary profilu i słownika w `profil_iot`. Porównaj je z `/profile`, `/dictionaries` i podpisanym feedem. |
| Klucz i odcisk | Pobierz aktualny zestaw z `/public-key`. Zapisz PEM po potwierdzeniu `kid`, odcisku i okresu ważności osobnym kanałem u Operatora. Ustaw `klucze[].kid`, `plik_pem`, `odcisk_sha256` i, jeśli dotyczy, `wazny_do`. |
| TERC punktu | Ustal gminę miejsca instalacji według eTERYT GUS i karty punktu. Wpisz siedem cyfr jako tekst w `terc`, z wiodącymi zerami. `2061011` w przykładzie oznacza Białystok. |
| Stan | Wybierz trwały katalog dostępny dla konta usługi i wskaż `plik_stanu`. `inicjalizuj` utworzy plik i zapisze sekwencję oraz identyfikatory zastanych komend. |
| Wyjście | Na stanowisku wybierz `wyjscie.typ=symulacja`. Dla docelowej konfiguracji ustal lokalną funkcję w DTR sterownika. W C tor audio wymaga również zatwierdzonego pakietu WAV i danych wyjścia audio/PTT. |

Katalog adresów, odsyłacze do GUS, próbki i pochodzenie WAV są w [Źródłach](ZRODLA.md). Użyj plików [przykładowej konfiguracji Python](odbiornik/konfiguracja.przyklad.json) i [przykładowej konfiguracji C](odbiornik-c/konfiguracja.przyklad.json) jako szablonów. Ścieżka względna do PEM jest liczona od katalogu konfiguracji.

### Konfiguracja dla produkcji

| Parametr | Wartość w przykładach |
|---|---|
| `serwer` | `https://alarm.gov.pl` bez ścieżki dokumentacji ani API |
| `srodowisko`, `klasa_urzadzenia` | `production`, `SIREN_CONTROLLER` |
| `profil_iot`, odstęp i timeout | `0.1`, 30 s i 10 s |
| `kid` | `plcap-iot-gov-2026-01` |
| SHA-256 klucza publicznego w formacie SPKI DER | `60d70f1010bb4301a029c67db1e96d89772fff7d6c0a9464c6070dc2d0faa8eb` |
| `plik_stanu` | W katalogu `/var/lib/odbiornik-iot-feed/` plik `stan-alarm-gov-pl-python-01.json` lub `stan-alarm-gov-pl-c-01.json` |

1. Skopiuj przykład z katalogiem `klucze/`. Ustaw siedmiocyfrowy TERC miejsca instalacji. Zostaw `obserwacja` i `symulacja`. Wybierz jeden klient dla danego toru. Jednostki systemd mają wspólną nazwę i ścieżkę konfiguracji, więc instaluje się jeden wariant.
2. Próbki PEM i odcisk pochodzą z publicznego odczytu 21.12.2026. Porównaj je z [aktualnym zestawem](https://alarm.gov.pl/api/v1/iot/public-key) i [plikiem PEM](https://alarm.gov.pl/api/v1/iot/public-key.pem). Przed dopuszczeniem sprzętu potwierdź u Operatora powiązanie domeny, `kid` i pełnego odcisku poza kanałem pobrania. Odnotuj potwierdzenie w karcie urządzenia. Pole `_zatwierdzil` to miejsce na ten wpis. Odbiornik podczas pracy ufa wyłącznie kluczom przypiętym lokalnie.
3. Na nowym punkcie przygotuj zapisywalny, trwały katalog stanu. Wykonaj `sprawdz`, potem jednorazowe `inicjalizuj` i `uruchom` w obserwacji. Inicjalizacja zapisze identyfikatory zastanych komend bez uruchamiania wyjścia. Po restarcie używaj istniejącego stanu. Utrata historii wymaga jej odtworzenia i decyzji obsługi.
4. Przy migracji z `alarm.soia.info` użyj nowej konfiguracji, klucza dla alarm.gov.pl i osobnego pliku stanu. Wcześniejsza instalacja także raportowała `environment=production`. Od 1.2.0 odbiornik zapisuje też adres serwera i odmawia użycia stanu przypisanego do innego adresu, również z `--wymus`. Starszy plik bez pola `serwer` zostanie powiązany przy kolejnym zapisie. Dlatego nie przenoś starego stanu z instalacji testowej.
5. Uzgodnij próby z właścicielem i wykonaj [odbiór sprzętowy](PROTOKOL-ODBIORU-SPRZETOWEGO.md). Komenda widziana tylko w obserwacji może nadal kwalifikować się do wykonania. Przełączenie na wyjście sprzętowe zaplanuj przy braku aktywnych komend dla punktu, aby trwające polecenie nie wywołało sygnału po zmianie trybu.

### Wybór profilu i próba odwołania

| `profil_iot` | Słownik i ścieżka | Znaczenie komend |
|---|---|---|
| `"0.1"` (domyślny) | `2026.1`, `/api/v1/iot/feed` | START uruchamia alarm. CANCEL_PENDING cicho anuluje wskazany oczekujący start. |
| `"0.2"` | `2026.2`, `/api/v1/iot/0.2/feed` | Dodatkowo ALL_CLEAR z wymaganym `announcedCommandId`, pustym `replacesCommandIds` i kodem `SIREN_ALL_CLEAR_CONTINUOUS_3M` wywołuje ciągły sygnał odwołania przez 180 s. Początek emisji musi przypaść w 300-sekundowym oknie decyzji. |

`profile` i `dictionaries` są dostępne pod tym samym prefiksem co wybrany feed. Klucze obu profili publikuje `/api/v1/iot/public-key`. Konfiguracje starszego klienta z pojedynczymi wartościami `["0.1"]` i `["2026.1"]` nadal działają. Obecność kodu odwołania w słowniku 0.2 nie rozstrzyga, czy Operator włączył jego publikację. Przy przejściu na 0.2 ustaw `"profil_iot": "0.2"`, usuń stare listy wersji i wskaż osobny `plik_stanu`, np. zmień końcówkę `-01.json` na `-02.json`. Przed włączeniem wyjścia zainicjalizuj stan w trybie obserwacji. W katalogu stanu C można współdzielić jeden fizyczny tor, dlatego lokalna blokada toru i potwierdzenie zwolnienia PTT muszą dotyczyć tej samej instalacji.

Stanowisko `python3 odbiornik/stanowisko_testowe.py --katalog lab --scenariusz odwolanie` generuje profil 0.2 i klucz demo. Test automatyczny `make -C odbiornik-c e2e-180` odtwarza całą próbę. Wydanie dyspozycji w CAP_ALERT jest odrębną decyzją uprawnionego operatora, zależną od ustawień wdrożenia. [Kontrakt ALL_CLEAR](https://github.com/KGPSP/CAP_ALERT/blob/61b6baebd0d199a9f69a885e0a5da8e8a89d6a67/docs/adr/ADR-0164-dzwiekowe-odwolanie-alarmu-all-clear.md)

## 2. Sprawdź publiczny odczyt

Poniższe polecenia pobierają oba profile i ich wspólny klucz z alarm.gov.pl. Kopie w katalogu tymczasowym służą do porównania z [wynikiem odbiorników](README.md#pierwsze-połączenie-bez-sprzętu). Nagłówki `Date`, `ETag` i `Cache-Control` pomagają odróżnić odpowiedź aktualną od kopii. Kopia ma wartość do badania podpisu po wygaśnięciu, a wykonanie wymaga świeżej odpowiedzi.

```sh
odczyt=$(mktemp -d)
serwer=https://alarm.gov.pl
for zasob in profile dictionaries feed 0.2/profile 0.2/dictionaries 0.2/feed public-key; do
    plik=$(printf '%s' "$zasob" | tr '/' '-')
    curl --fail --silent --show-error --max-time 10 \
        -H 'Accept: application/json' -D "$odczyt/$plik.headers" \
        "$serwer/api/v1/iot/$zasob" -o "$odczyt/$plik.json" || break
done
curl --fail --silent --show-error --max-time 10 \
    "$serwer/api/v1/iot/public-key.pem" -o "$odczyt/klucz.pem"
printf '%s\n' "$odczyt"
```

Odcisk oblicza się z reprezentacji DER klucza publicznego `SubjectPublicKeyInfo`. Polecenie poniżej przyjmuje pobrany plik `klucz.pem`. Zapisz w karcie urządzenia wynik porównania z odciskiem uzyskanym od Operatora.

```sh
openssl pkey -pubin -in "$odczyt/klucz.pem" -outform DER | openssl dgst -sha256
```

Polecenie `sprawdz` porównuje klasy i kody sygnałów w profilu i słowniku. Weryfikuje środowisko, algorytm, bieżący `kid`, zgodność odcisku z PEM i lokalnym kluczem, nagłówek Date oraz podpis i świeżość koperty. `klucz` służy do pozyskania lub diagnostyki klucza. Zwykłe pobieranie feedu korzysta z lokalnej listy zatwierdzonych kluczy. W czasie rotacji utrzymuj w niej zatwierdzone klucze przez okres uzgodnionego nakładania ważności.

## 3. Przenieś reguły do własnego klienta

1. Pobierz ograniczoną rozmiarem odpowiedź przez HTTPS. Przy 429 i 503 uwzględnij `Retry-After`. Okres wskazany przez `Retry-After` licz od odebrania odpowiedzi.
2. Po sparsowaniu JSON wybierz zaufany klucz po `signature.kid`. Sprawdź Ed25519 i dokładny zakres `["feed-without-signature"]` nad kanonicznym JSON z pominiętym głównym polem `signature`. [Wektory testowe](odbiornik/dane_testowe/)
3. Sprawdź tożsamość strumienia, klasę i teren urządzenia, świeżość według aktualnego UTC oraz rosnącą sekwencję. W 0.2 zweryfikuj integralność wszystkich komend przed podjęciem decyzji.
4. Sprawdź klasę i zawieranie TERC dla każdej komendy, również anulowania. Rozpatrz `CANCEL_PENDING`, następnie `START`, a w 0.2 także `ALL_CLEAR`. Odwołanie dźwiękowe działa niezależnie od lokalnej historii START. SIMC, ULIC i niepełny sześciocyfrowy TERC nie kwalifikują wyjścia.
5. Zapisz identyfikatory przed przekazaniem poleceń do adaptera. W 0.2 zachowaj trwały ślad obsłużonych ID także po upływie retencji szczegółów. Po osiągnięciu limitu pojemności odbiornik odmawia nowych zleceń.
6. Zajęty tor w profilu 0.2 odracza próbę. Po zwolnieniu sprawdź ważność koperty i okno polecenia ponownie. Odpowiedź 304 nie przedłuża ważności. Rozpoczęty sygnał kończy swój cykl.
7. Wynik adaptera zapisz osobno. Po niepotwierdzonym OFF wstrzymaj następne starty. Skuteczność fizycznego odcięcia podlega próbie na urządzeniu.

`feedExpiresAt`, okno startu i czas sygnału to trzy osobne wartości. Kwalifikacja wymaga ważnej kopii oraz ważnego okna. Rozpoczęty sygnał trwa przez nominalny czas po jego starcie. Szczegóły dotyczące aktualnego kodu i prób brzegowych są w [Weryfikacji](WERYFIKACJA.md).

## 4. Uruchom obie implementacje na tym samym stanowisku

Rozpocznij w katalogu zawierającym `odbiornik/` i `odbiornik-c/`. Potrzebujesz Pythona 3.9+, `venv`, kompilatora C i bibliotek z instrukcji [budowy C](odbiornik-c/README.md#3-budowa-i-instalacja-debian-raspberry-pi-os). Na macOS Makefile szuka OpenSSL przez Homebrew. Na Debianie do tego przykładu wystarczą `build-essential`, `libcurl4-openssl-dev`, `libssl-dev` i `python3-venv`.

```sh
roboczy=$(mktemp -d)
python3 -m venv "$roboczy/venv"
py="$roboczy/venv/bin/python"
"$py" -m pip install -r odbiornik/requirements.txt
make -C odbiornik-c
```

Stanowisko nasłuchuje na `127.0.0.1` i tworzy osobny klucz Ed25519 dla `demo`. Port wybiera system. Oba odbiorniki dostają kopię tej samej konfiguracji z oddzielnymi plikami stanu. Inicjalizacja odbywa się przed pojawieniem się komendy, a pierwsze kwalifikujące pobranie po przejściu granicy sekwencji.

```sh
(
    set -eu
    lab="$roboczy/lab"
    "$py" odbiornik/stanowisko_testowe.py --katalog "$lab" --port 0 \
        --scenariusz start --opoznienie-s 20 > "$roboczy/serwer.log" 2>&1 &
    pid=$!
    trap 'kill "$pid" 2>/dev/null || true' EXIT
    for i in 1 2 3 4 5; do
        [ -s "$lab/konfiguracja-lab.json" ] && break
        sleep 1
    done
    "$py" - "$lab" <<'PY'
import json
import sys
from pathlib import Path

lab = Path(sys.argv[1])
config = json.loads((lab / "konfiguracja-lab.json").read_text(encoding="utf-8"))
assert config["tryb"] == "obserwacja" and config["wyjscie"]["typ"] == "symulacja"
for wariant in ("python", "c"):
    config["plik_stanu"] = f"stan-{wariant}.json"
    (lab / f"{wariant}.json").write_text(json.dumps(config), encoding="utf-8")
PY
    "$py" odbiornik/odbiornik_iot_feed.py sprawdz -k "$lab/python.json"
    odbiornik-c/odbiornik-iot-feed sprawdz -k "$lab/c.json"
    "$py" odbiornik/odbiornik_iot_feed.py inicjalizuj -k "$lab/python.json"
    odbiornik-c/odbiornik-iot-feed inicjalizuj -k "$lab/c.json"
    sleep 25
    "$py" odbiornik/odbiornik_iot_feed.py --debug uruchom --raz -k "$lab/python.json"
    odbiornik-c/odbiornik-iot-feed --debug uruchom --raz -k "$lab/c.json"
)
```

Oba dzienniki powinny zawierać `zdarzenie=OBSERWACJA`. Pole `obserwacje` w każdym pliku stanu zawiera decyzję dla tego samego `iotCommandId`. Jeśli inicjalizacja poda `komendy zastane=1`, zacznij od nowego katalogu roboczego. Inicjalizacja potraktowała komendę jako zastaną.

## 5. Wybierz punkt integracji

| Część | Python | C |
|---|---|---|
| Transport i pętla | `pobierz`, `Odbiornik.jeden_cykl` | `http_curl.c`, `odbiornik.c` |
| Podpis i kwalifikacja | `sprawdz_podpis`, `ocen_feed`, `obszar_obejmuje` | `podpis.c`, `json.c`, `ocena.c`, `terc.c` |
| Trwały stan | `Stan`, `zapisz_stan`, `Odbiornik._zastosuj` | `stan.c`, `odbiornik.c` |
| Adapter | `WyjsciePolecenie` z lokalnymi programami `start`/`stop` | `cykl.c`, `pakiet.c`, `audio_alsa.c` albo `audio_plik.c` |

Jeśli urządzenie samo generuje alarm wywoływany z wejścia lokalnego, zacznij od [wersji Python](odbiornik/README.md). Dla zintegrowanego toru WAV, LINE OUT i PTT zacznij od [wersji C](odbiornik-c/README.md). [Modernizacja sterownika](MODERNIZACJA.md) opisuje, gdzie umieścić odbiornik przy zamkniętym firmware, wejściu lokalnym lub dostępnym SDK producenta.
