# Integracja z publicznym IoT Feed

Odbiornik działa lokalnie przy syrenie. Pobiera podpisany wykaz poleceń z `alarm.soia.info`, kwalifikuje komendy i przekazuje decyzję do wyjścia dobranego do urządzenia. Ten przewodnik prowadzi od sprawdzenia kontraktu do pierwszej próby na stanowisku bez toru alarmowego.

| Warstwa | Co opisuje |
|---|---|
| CAP 1.2 | Format komunikatu ostrzegawczego, w tym status, typ wiadomości i obszar. [Standard OASIS](https://docs.oasis-open.org/emergency/cap/v1.2/CAP-v1.2-os.html) |
| PL-CAP | Polski profil komunikatu CAP. |
| `PL-CAP-DIST-IOT` | Profil dystrybucji poleceń do urządzeń. W tym przykładzie sterownik czyta JSON przez HTTPS i weryfikuje podpis Ed25519. [Metadane profilu Operatora](https://alarm.soia.info/api/v1/iot/profile) |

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
        A->>A: Weryfikacja profilu, czasu, sekwencji i podpisu
        A->>A: Anulowania, kwalifikacja START według TERC i okna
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
| Adres i wersje | Adres bazowy w `serwer`. Wersje obsługiwane przez kod w `wersje_profilu` i `wersje_slownika`. Porównaj je z `/profile`, `/dictionaries` i podpisanym feedem. |
| Klucz i odcisk | Pobierz aktualny zestaw z `/public-key`. Zapisz PEM po potwierdzeniu `kid`, odcisku i okresu ważności osobnym kanałem u Operatora. Ustaw `klucze[].kid`, `plik_pem`, `odcisk_sha256` i, jeśli dotyczy, `wazny_do`. |
| TERC punktu | Ustal gminę miejsca instalacji według eTERYT GUS i karty punktu. Wpisz siedem cyfr jako tekst w `terc`, z wiodącymi zerami. `2061011` w przykładzie oznacza Białystok. |
| Stan | Wybierz trwały katalog dostępny dla konta usługi i wskaż `plik_stanu`. `inicjalizuj` utworzy plik i zapisze sekwencję oraz identyfikatory zastanych komend. |
| Wyjście | Na stanowisku wybierz `wyjscie.typ=symulacja`. Dla docelowej konfiguracji ustal lokalną funkcję w DTR sterownika. W C tor audio wymaga również zatwierdzonego pakietu WAV i danych wyjścia audio/PTT. |

Katalog adresów, odsyłacze do GUS, próbki i pochodzenie WAV są w [Źródłach](ZRODLA.md). Użyj plików [przykładowej konfiguracji Python](odbiornik/konfiguracja.przyklad.json) i [przykładowej konfiguracji C](odbiornik-c/konfiguracja.przyklad.json) jako szablonów. Ścieżka względna do PEM jest liczona od katalogu konfiguracji.

## 2. Sprawdź publiczny odczyt

Poniższe polecenia zapisują metadane i kopię odpowiedzi we wskazanym katalogu. Nagłówki `Date`, `ETag` i `Cache-Control` pomagają odróżnić odpowiedź aktualną od kopii. Kopia ma wartość do badania podpisu po wygaśnięciu, a wykonanie wymaga świeżej odpowiedzi.

```sh
odczyt=$(mktemp -d)
serwer=https://alarm.soia.info
for zasob in profile dictionaries public-key; do
    curl --fail --silent --show-error --max-time 10 \
        -H 'Accept: application/json' \
        "$serwer/api/v1/iot/$zasob" -o "$odczyt/$zasob.json"
done
curl --fail --silent --show-error --max-time 10 \
    -H 'Accept: application/json' -D "$odczyt/feed.headers" \
    "$serwer/api/v1/iot/feed" -o "$odczyt/feed.json"
printf '%s\n' "$odczyt"
```

Odcisk oblicza się z reprezentacji DER klucza publicznego `SubjectPublicKeyInfo`. Polecenie poniżej przyjmuje pobrany plik `klucz.pem`. Zapisz w karcie urządzenia wynik porównania z odciskiem uzyskanym od Operatora.

```sh
openssl pkey -pubin -in klucz.pem -outform DER | openssl dgst -sha256
```

Na podstawie konfiguracji `sprawdz` sprawdza bieżące metadane, połączenie, zegar i podpis odpowiedzi. `klucz` służy do pozyskania lub diagnostyki klucza. Zwykłe pobieranie feedu korzysta z lokalnej listy zatwierdzonych kluczy. W czasie rotacji utrzymuj w niej zatwierdzone klucze przez okres uzgodnionego nakładania ważności.

## 3. Przenieś reguły do własnego klienta

1. Pobieraj feed z limitem czasu i rozmiaru, z walidacją TLS. Przetwarzaj nową treść przy HTTP 200 i oczekiwanym typie dokumentu. Wysyłaj `If-None-Match` tylko podczas ważności kopii powiązanej z zapisanym ETag. 304 nie zmienia jej terminu ważności. Dla 429 odczytaj `Retry-After`, a dla awarii stosuj odstępy między ponowieniami zgodne z ustaleniami z Operatorem.
2. Sprawdź strukturę, uzgodniony profil, wersje, środowisko i `sequence`. Pobrany dokument oceń według aktualnego UTC po odbiorze. Przy `now >= feedExpiresAt` kopia jest nieważna. Limit czasu odtwarzania mierz zegarem monotonicznym.
3. Usuń wyłącznie główne pole `signature` i zbuduj kanoniczne bajty JSON, sortując klucze obiektów i zachowując kolejność w tablicach. Weryfikuj `Ed25519`, `signedFields=["feed-without-signature"]` i podpis `value` zakodowany w base64url. Wybierz klucz tylko z zaufanej mapy po `signature.kid`. Porównaj wynik z podpisanym wektorem z [danych testowych](odbiornik/dane_testowe/).
4. W `activeCommands` rozpatrz `CANCEL_PENDING` przed `START`. Anulowanie odnosi się do oczekującego startu wskazanego w `replacesCommandIds`. Uwzględnij także start wskazany w tym samym feedzie. Już rozpoczęty cykl ma własny przebieg. Kod `SIREN_CANCEL_PENDING` nie uruchamia dźwięku odwołania.
5. `START` w tym profilu wymaga `SIREN_CONTROLLER`, `SIREN_ALARM_MODULATED_3M`, statusu `Actual`, stanu `Published`, zgodnego TERC i chwili startu w `actionNotBefore`–`actionNotAfter`. Odebrany wcześniej start można zanotować jako oczekujący i ocenić w kolejnej świeżej kopii. Dostarczenie dokumentu przed końcem okna pozostawia do sprawdzenia czas faktycznego startu.
6. Przy kilku geokodach wystarczy jeden uznany kod obejmujący punkt. Dla `2061011` pasuje równy kod `2061011`, powiat `2061` lub województwo `20`. Gmina miejsko-wiejska z rodzajem `3` obejmuje własne części z rodzajami `4` i `5`. SIMC, ULIC i sześciocyfrowy TERC nie kwalifikują wyjścia. [Słownik i źródło TERC](ZRODLA.md)
7. Zapisz decyzję pod `iotCommandId` przed przekazaniem zlecenia. Nowszy `sequence` może zawierać ten sam id. Zapisz wynik osobno, a po restarcie rozpoznaj próbę z wynikiem nieznanym. Przy zajętym torze zarejestruj zbieg komend. W obserwacji zapisuj kwalifikację bez wywoływania adaptera.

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
