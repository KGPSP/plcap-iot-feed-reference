# Odbiornik w Pythonie

Odbiornik pobiera publiczny IoT Feed, sprawdza podpis i wybiera polecenia dla skonfigurowanego TERC. W obserwacji zapisuje decyzję. W trybie wykonania używa symulacji lub lokalnych programów `start` i `stop`. Ten wariant pasuje do sterownika, który sam odtwarza sygnał po wywołaniu wejścia lub funkcji. Tor WAV z PTT opisuje [wersja C](../odbiornik-c/README.md).

## Uruchomienie i testy

Wymagania to Python 3.9+, biblioteka `cryptography` i system zgodny z POSIX. W katalogu `odbiornik/` wykonaj:

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r requirements.txt
python -m unittest -v test_odbiornik_iot_feed.py
python odbiornik_iot_feed.py --wersja
```

Do pierwszej próby połączenia z alarm.gov.pl użyj [konfiguracji przykładowej](konfiguracja.przyklad.json) w trybie obserwacji. Priorytetem przed instalacją jest potwierdzenie klucza i TERC punktu. `sprawdz` wykonuje odczyty i sprawdza podpis bieżącej kopii. Ścieżka `plik_stanu` będzie potrzebna przy `inicjalizuj` oraz `uruchom`. [Skąd wziąć dane](../ZRODLA.md)

```sh
python odbiornik_iot_feed.py sprawdz -k konfiguracja.przyklad.json
```

[Wspólne stanowisko](../INTEGRACJA.md#4-uruchom-obie-implementacje-na-tym-samym-stanowisku) generuje własną konfigurację i klucz. Polecenie `uruchom --raz` wykonuje jedno pobranie. Globalną opcję `--debug` umieść przed `uruchom`. Oczekiwaną kwalifikację potwierdza wpis `zdarzenie=OBSERWACJA` i rekord w `stan-*.json`.

## Instalacja w systemd na Debianie

Poniższy przykład zakłada nową instalację w trybie obserwacji. Wykonaj polecenia w katalogu `odbiornik/`. Usługa korzysta z pakietu `python3-cryptography` w systemowym Pythonie. Przy aktualizacji zachowaj własną konfigurację, klucze i stan. [Przejście z instalacji testowej](../INTEGRACJA.md#konfiguracja-dla-produkcji)

```sh
sudo apt install python3 python3-cryptography ca-certificates
sudo useradd --system --home /var/lib/odbiornik-iot-feed --shell /usr/sbin/nologin odbiornik
sudo install -d -o odbiornik -g odbiornik -m 0750 /var/lib/odbiornik-iot-feed
sudo install -d -m 0755 /opt/odbiornik-iot-feed /etc/odbiornik-iot-feed/klucze
sudo install -m 0644 odbiornik_iot_feed.py README.md /opt/odbiornik-iot-feed/
sudo install -m 0644 klucze/plcap-iot-gov-2026-01.pem /etc/odbiornik-iot-feed/klucze/
sudo install -m 0644 konfiguracja.przyklad.json /etc/odbiornik-iot-feed/konfiguracja.json
sudo install -m 0644 systemd/odbiornik-iot-feed.service /etc/systemd/system/
sudo systemctl daemon-reload
```

Po wpisaniu właściwego TERC w pliku konfiguracji sprawdź odczyt na koncie usługi. Przy pierwszej instalacji zainicjalizuj stan i uruchom obserwację. Przy wznowieniu pracy pomiń inicjalizację.

```sh
konf=/etc/odbiornik-iot-feed/konfiguracja.json
program=/opt/odbiornik-iot-feed/odbiornik_iot_feed.py
sudo -u odbiornik /usr/bin/python3 "$program" sprawdz -k "$konf" &&
sudo -u odbiornik /usr/bin/python3 "$program" inicjalizuj -k "$konf" &&
sudo systemctl start odbiornik-iot-feed.service
sudo journalctl -u odbiornik-iot-feed.service -n 30 --no-pager
```

## Jak czytać kod

| Kolejność | Co otworzyć w `odbiornik_iot_feed.py` |
|---|---|
| Wczytanie danych lokalnych | `wczytaj_konfiguracje`, `_wczytaj_klucze`. Sprawdzają typ i odcisk SHA-256 SPKI DER. `aktywne_klucze` dobiera klucz według okresu ważności. |
| Pobranie kopii | `pobierz`, `naglowki_zadania`, `Odbiornik.jeden_cykl`. Obsługują HTTP i zapisany ETag. |
| Weryfikacja | `kanoniczny_json`, `sprawdz_podpis`, `ocen_feed`. Wynik `Ocena` jest planem decyzji, który można testować bez uruchamiania wyjścia. |
| Kwalifikacja adresata | `obszar_obejmuje`, `geokod_obejmuje`, `komenda_obejmuje`. Jednokierunkowe zawieranie TERC wykorzystuje kod z karty urządzenia. |
| Zapis i przejście do wyjścia | `Stan`, `zapisz_stan`, `Odbiornik._zastosuj`, `Odbiornik._wykonaj_partie`. Tu sekwencja, ETag oraz decyzja o wykonaniu trafiają do trwałego stanu. |
| Wykonanie | `WyjsciePolecenie`, `SterownikSyreny`. Lokalna konfiguracja definiuje program i argumenty. Wpis cyklu zawiera `iotCommandId`. |

`stanowisko_testowe.py` wystawia skrócony zestaw endpointów na loopbacku i podpisuje odpowiedzi kluczem laboratoryjnym. `test_odbiornik_iot_feed.py` sprawdza podpis, TERC, czas, stan, zachowanie przy awarii HTTP i scenariusze stanowiska. Testy publicznego serwera uruchamia się opcjonalnie przez `ODBIORNIK_TEST_ZYWY=1`.

## Podłączenie własnego adaptera

Najpierw określ w DTR, czy wejście wyzwala pełny cykl, czy wymaga podtrzymania przez czas alarmu. Jeśli kod instalacji potrzebuje dedykowanego programu, uzupełnij `wyjscie` w kopii konfiguracji. `start` i `stop` są tablicami argumentów, które `subprocess.run` wykonuje bez powłoki. Identyfikator `IOT_COMMAND_ID` i kod `IOT_SIGNAL_CODE` są danymi dla programu lokalnego. Ścieżka programu i lista argumentów pozostają pod kontrolą konfiguracji urządzenia.

Dla sprzętowego profilu `0.2` podaj także `wyjscie.odwolanie` jako tablicę argumentów wywołującą program ciągłego sygnału odwołania. Odbiornik przekazuje do tego programu odrębny kod `SIREN_ALL_CLEAR_CONTINUOUS_3M`. Opcjonalny `wyjscie.stan_toru` odpytuje adapter o dostępność wspólnego toru. Kod 0 oznacza wolny tor, 1 zajęty, a błąd odczytu blokuje start.

Kod `0` sygnalizuje sukces wywołania. Ustal z producentem, czy oznacza on przyjęcie zlecenia, zmianę stanu wejścia, czy wynik całego cyklu. Upływ czasu albo kod błędu zapisuje się jako usterkę. Przy starcie i zamknięciu usługi odbiornik próbuje przywrócić stan bezpieczny. Sprzętowy limit utrzymania wejścia trzeba sprawdzić z adapterem.

W [przykładzie przekaźnika](przyklady/syrena-przekaznik.sh) wartości linii i zachowanie wyjścia są przykładowe. Do zastosowania na urządzeniu potrzebna jest DTR. Wyniki prób i zakres odbioru opisuje [Weryfikacja](../WERYFIKACJA.md).
