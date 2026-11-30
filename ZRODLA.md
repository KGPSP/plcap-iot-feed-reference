# Źródła do integracji z publicznym IoT Feed

## Standard i profil dystrybucji

- **CAP 1.2** określa wspólny format komunikatów ostrzegawczych, w tym schemat komunikatu XML. Standard OASIS opublikowano 1 lipca 2010 r. [OASIS Common Alerting Protocol 1.2](https://docs.oasis-open.org/emergency/cap/v1.2/CAP-v1.2-os.html)
- **PL-CAP** to polski profil komunikatu ostrzegawczego oparty na CAP 1.2. **PL-CAP-DIST** opisuje dystrybucję do kanałów, a **PL-CAP-DIST-IOT** udostępnia sterownikom podpisany, jednokierunkowy wykaz poleceń w JSON. Alerty dla ludności są dostępne w osobnym interfejsie informacyjnym. [Słownik SOiA](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z1-SLOWNIK/) · [Analiza kierunkowa SOIA KG PSP, część V](https://kgpsp.github.io/soia-analiza-zasiegu/)

## Punkty dostępu Operatora

Krajowa instrukcja konfiguracji odbiornika v0.1 z 8.09.2026, oznaczona „AKCEPTACJA – BIŁ KG PSP”, opisuje adresy API, konfigurację, zaufanie i próby klienta. Z6 do projektu wytycznych SOiA 0.5 z 10.09.2026 opisuje publiczny odczyt w ramach poziomu 0. [Instrukcja konfiguracji odbiornika](https://kgpsp.github.io/WYTYCZNE_SOIA/pdf/INSTRUKCJA_KONFIGURACJI_ODBIORNIKA_IOT_FEED_KRAJ_v0.1.pdf) · [Z6 — Publiczny IoT Feed](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z6-POZIOM-0-PUBLICZNY-WYKAZ/)

Instalacja testowa działa pod adresem `https://alarm.soia.info`. Docelowym adresem produkcyjnym jest `https://alarm.gov.pl`. Zestawienie poniżej dokumentuje odczyt **z instalacji testowej** z 18.11.2026. Wymienione adresy odpowiedziały wówczas na publiczne żądania `GET` kodem HTTP 200.

| Co pobrać | Co zwróciła usługa | Adres |
| --- | --- | --- |
| Feed IoT | Podpisana koperta `PL-CAP-DIST-IOT` z `activeCommands` i informacyjnym `eventWindow`. Pole `environment` miało wartość `production`. | [GET /api/v1/iot/feed](https://alarm.soia.info/api/v1/iot/feed) |
| Profil | `profileVersion` `0.1`, `direction` `one-way`, `readOnly` `true`, klasa `SIREN_CONTROLLER`. | [GET /api/v1/iot/profile](https://alarm.soia.info/api/v1/iot/profile) |
| Słowniki | `dictionaryVersion` `2026.1`, kody `SIREN_ALARM_MODULATED_3M` i `SIREN_CANCEL_PENDING`. | [GET /api/v1/iot/dictionaries](https://alarm.soia.info/api/v1/iot/dictionaries) |
| Kontrakt API | `PL-CAP API` w wersji `1.68.0`, format OpenAPI `3.1.1`. Wersja kontraktu API i wersja profilu IoT są osobnymi polami. | [GET /api/openapi.json](https://alarm.soia.info/api/openapi.json) · [GET /api/openapi.yaml](https://alarm.soia.info/api/openapi.yaml) |
| Stan procesu API | `status` `ok`, `version` `0.6.0` i czas serwera. Gotowość konkretnego odbiornika ustala się na podstawie stanu i prób na urządzeniu. | [GET /api/healthz](https://alarm.soia.info/api/healthz) |
| Zestaw kluczy | JSON z `current` i `previous`, identyfikatorami `kid`, PEM, odciskami i datami rotacji. | [GET /api/v1/iot/public-key](https://alarm.soia.info/api/v1/iot/public-key) |
| Klucz PEM | Domyślnie bieżący klucz SPKI PEM. Parametr `kid` wybiera klucz z opublikowanego zestawu. | [GET /api/v1/iot/public-key.pem](https://alarm.soia.info/api/v1/iot/public-key.pem) |

Dla JSON podaj `Accept: application/json`. Na tym hoście lista i feed alertów dla ludności mają adresy z prefiksem `/api/public/`. OpenAPI opisywał `alarm.soia.info` jako publiczną instancję demonstracyjną. Podpisana wartość `environment=production` identyfikuje strumień w zapisanej kopercie z tej instalacji testowej. Dla docelowego `alarm.gov.pl` dane zaufania i oczekiwane środowisko potwierdza osobno Operator. [Lista alertów](https://alarm.soia.info/api/public/alerts) · [Feed alertów](https://alarm.soia.info/api/public/feed.json) · [Opis serwerów w OpenAPI](https://alarm.soia.info/api/openapi.json)

## Klucz, odcisk i rotacja

Oblicz SHA-256 z bajtów klucza w formacie **SPKI DER** i porównaj z odciskiem zwróconym w zestawie kluczy. Przed wpisaniem klucza do zaufanej konfiguracji potwierdź u Operatora powiązanie domeny, środowiska, `kid` i pełnego odcisku przez kanał niezależny od feedu. Przy rotacji uzgodnij datę aktywacji, okres równoległego zaufania i termin wycofania. Skorzystaj z kontaktu do Biura Informatyki i Łączności KG PSP lub z ustalonej drogi przez koordynatora SOiA. [Instrukcja krajowa, rozdz. 5](https://kgpsp.github.io/WYTYCZNE_SOIA/pdf/INSTRUKCJA_KONFIGURACJI_ODBIORNIKA_IOT_FEED_KRAJ_v0.1.pdf#page=6) · [KG PSP — Biura i wydziały](https://www.gov.pl/web/kgpsp/biura-kgpsp)

Odczyt z testowego `alarm.soia.info` z 18.11.2026 pokazał `plcap-iot-soia-2026-02` jako bieżący klucz Ed25519, aktywowany 22.08.2026. Odcisk `cbdba8255dcef3885912d6b711a56d57463ecbece9cc6af00e0381dd19a7e014` obliczony z pobranego PEM zgadzał się z metadanymi, lokalnymi kopiami i odciskiem odnotowanym 8.09.2026 w instrukcji krajowej. Instrukcja opisuje ten zapis jako obserwację odpowiedzi API. Klucz i odcisk przytoczone w tym pomiarze odnoszą się do instalacji testowej. Produkcyjny PEM, jego `kid` i pełny odcisk dla `alarm.gov.pl` wymagają odrębnego potwierdzenia u Operatora. Poprzedni `plcap-iot-soia-2026-01` nadal był dostępny w `previous` i do pobrania w PEM. Pole `retiresAt` wskazywało 1.10.2026. [Zestaw kluczy Operatora](https://alarm.soia.info/api/v1/iot/public-key) · [Kopia odpowiedzi z 17.11.2026](odbiornik/dane_testowe/public-key-alarm-soia-2026-11-17.json) · [Przygotowanie produkcyjnego pliku stanu i konfiguracji](INTEGRACJA.md#konfiguracja-dla-produkcji)

## TERC dla punktu alarmowego

W eTERYT GUS wybierz wiersz **TERC** w tabeli „Pliki pełne”, kolumnę „podstawowa”, a następnie „Pobierz”. Dla gminy zapisz siedem znaków `WOJ` + `POW` + `GMI` + `RODZ`, łącznie z zerami wiodącymi. GUS dostarcza identyfikator i stan rejestru, a właściwy Organ przypisuje kod gminy do konkretnego toru w karcie instalacji. SIMC opisuje miejscowości, a ULIC ulice. [GUS — pobieranie pełnych plików TERC](https://eteryt.stat.gov.pl/eTeryt/rejestr_teryt/udostepnianie_danych/baza_teryt/uzytkownicy_indywidualni/pobieranie/pliki_pelne.aspx) · [GUS — struktura TERC](https://eteryt.stat.gov.pl/eTeryt/rejestr_teryt/udostepnianie_danych/baza_teryt/uzytkownicy_indywidualni/pobieranie/pliki_pelne_struktury.aspx) · [Z9 — mapa torów i obszaru](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z9-KARTA-KONFIGURACJI/)

## Klient referencyjny, checklista i wektory testowe

OpenAPI wskazuje `KGPSP/CAP_ALERT` jako kontakt zespołu PL-CAP. Rozdział 13 instrukcji krajowej wymienia pliki referencyjne. Publiczny odczyt repozytorium i jego metadanych w GitHub API zwrócił HTTP 404 w dniu 18.11.2026. O wydanie lub rewizję zgodną z wdrażanym profilem poproś Operatora za pośrednictwem BIŁ KG PSP. Wskaż klienta `docs/standards/iot/reference-client.md`, checklistę `docs/standards/iot/conformance-checklist.md` (IOT-CONF-001–043) i zestaw `docs/standards/iot/golden-vectors/`. Wymaganie ODB-19 opisuje zawartość wzorca Ed25519, w tym kanoniczny JSON i jego SHA-256. [Instrukcja krajowa, rozdz. 13](https://kgpsp.github.io/WYTYCZNE_SOIA/pdf/INSTRUKCJA_KONFIGURACJI_ODBIORNIKA_IOT_FEED_KRAJ_v0.1.pdf#page=15) · [Wymagania SS100 v0.2, ODB-19](https://kgpsp.github.io/WYTYCZNE_SOIA/pdf/WYMAGANIA_SS100_SMS_IOT_FEED_v0.2.pdf#page=18) · [BIŁ KG PSP](https://www.gov.pl/web/kgpsp/biura-kgpsp)

Do testu offline służą lokalna kopia podpisanego wektora `demo` wskazanego w ODB-19 i jego publiczny klucz. Osobna próbka z 17.11.2026 dokumentuje odpowiedź rzeczywistego feedu wraz z nagłówkami HTTP. Sprawdzono podpis Ed25519 obu zapisanych kopert. Publiczny opis prób instalacji zawiera Z10. [Wektor demo](odbiornik/dane_testowe/iot-feed-ed25519-demo.signed.json) · [PEM demo](odbiornik/dane_testowe/iot-feed-ed25519-demo.public.pem) · [Próbka feedu](odbiornik/dane_testowe/feed-alarm-soia-2026-11-17.json) · [Nagłówki](odbiornik/dane_testowe/feed-alarm-soia-2026-11-17.naglowki.txt) · [Z10 — Testy i odbiór](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z10-TESTY-I-ODBIOR/)

## WAV i pochodzenie pakietu

Rozporządzenie MSWiA z 14.05.2025, Dz.U. 2025 poz. 645, określa rodzaje i przebiegi sygnałów. MSWiA potwierdziło opracowanie przez Komendanta Głównego PSP wytycznych dotyczących wzorcowych cyfrowych plików alarmowych, ich dystrybucji i weryfikacji. Projekt wytycznych SOiA wskazuje, że wydanie pakietu i manifest do wdrożenia zatwierdza KG PSP. [Rozporządzenie w ELI](https://eli.gov.pl/eli/DU/2025/645/ogl) · [Odpowiedź MSWiA na interpelację nr 9953](https://api.sejm.gov.pl/sejm/term10/interpellations/9953/reply/DJLHQ8/body) · [Z4 — Katalog sygnałów i plików referencyjnych](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z4-KATALOG-SYGNALOW/)

Katalog `syreny_v20250528` zawiera manifest użyty w próbach. Pakiet do wdrożenia, odpowiadający mu plik sum i potwierdzenie wydania uzyskaj z KG PSP przez BIŁ. Publiczny adres zatwierdzonego archiwum i pliku sum pozostaje niepotwierdzony. [Manifest](odbiornik-c/pakiety/syreny_v20250528/manifest.json) · [Materiały referencyjne KG PSP](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z12-PODSTAWA-PRAWNA/) · [BIŁ KG PSP](https://www.gov.pl/web/kgpsp/biura-kgpsp)

KP PSP w Iławie udostępnia publiczne kopie nagrań, pobrane kontrolnie 18.11.2026. Dwie pozycje objęte lokalnym manifestem mają zgodne pełne sumy SHA-256 i rozmiary. Zgodność bajtów potwierdza integralność względem tego manifestu. Dopuszczenie pakietu i konkretnej instalacji wymaga udokumentowanej akceptacji i odbioru. [KP PSP w Iławie — Materiały OLiOC](https://www.gov.pl/web/kppsp-ilawa/materialy---olioc) · [Lokalny manifest](odbiornik-c/pakiety/syreny_v20250528/manifest.json)

| Nagranie | Porównanie z lokalnym manifestem | Kopia KP PSP w Iławie |
| --- | --- | --- |
| Ogłoszenie alarmu ludności | `ALARM`, zgodny SHA-256, 11 533 836 B | [1_alarm_ludnosci.wav](https://www.gov.pl/attachment/3f65ccf6-9f43-4b7e-8bf3-b1e5d84397f2) |
| Odwołanie alarmu | `ODWOLANIE`, zgodny SHA-256, 5 772 100 B | [4_odwolanie_alarmu.wav](https://www.gov.pl/attachment/02424358-d428-47ac-9673-b78a5d083810) |
| Alarm dla jednostki ochrony przeciwpożarowej | Poza zakresem tego manifestu | [2_alarm_osp.wav](https://www.gov.pl/attachment/41e1fad9-4ccb-4aa8-bf22-243608afc7ea) |
| Alarm ćwiczebny lub treningowy | Poza zakresem tego manifestu | [3_alarm_cwiczebny.wav](https://www.gov.pl/attachment/f3f1c0e5-60b3-4dce-b1c0-92880cf0e0eb) |

## Dokumentacja i stan konkretnego urządzenia

W wariancie A właściciel uzgadnia z PSP kartę punktu i protokół odbioru. Karta wiąże tor z TERC, środowiskiem, wersją kontraktu, zatwierdzonym kluczem i parametrami wyjścia. Instalator inicjalizuje stan na urządzeniu. Odbiornik zapisuje w nim zaakceptowaną sekwencję i historię poleceń. [Przykład Python](odbiornik/konfiguracja.przyklad.json) · [Przykład C](odbiornik-c/konfiguracja.przyklad.json) · [Z9 Karta konfiguracji](https://kgpsp.github.io/WYTYCZNE_SOIA/zalaczniki/Z9-KARTA-KONFIGURACJI/)
