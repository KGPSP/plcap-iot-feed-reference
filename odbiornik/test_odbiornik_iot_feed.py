"""
Testy odbiornika IoT Feed (wariant A). Uruchomienie:

    python3 -m unittest -v test_odbiornik_iot_feed.py

Test z żywym serwerem alarm.gov.pl (tylko odczyt GET) włącza zmienna środowiskowa:

    ODBIORNIK_TEST_ZYWY=1 python3 -m unittest -v test_odbiornik_iot_feed.py

Identyfikatory IOT-xx odpowiadają próbom z instrukcji krajowej (rozdz. 10),
IOT-CONF-xxx - checkliście zgodności CAP_ALERT.
"""
from __future__ import annotations

import contextlib
import copy
import email.utils
import gzip
import io
import json
import logging
import os
import sys
import tempfile
import threading
import time
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path

TU = Path(__file__).resolve().parent
sys.path.insert(0, str(TU))

import odbiornik_iot_feed as o  # noqa: E402
import stanowisko_testowe as lab  # noqa: E402
from cryptography.hazmat.primitives.asymmetric import ec  # noqa: E402
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey  # noqa: E402
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat  # noqa: E402

DANE = TU / "dane_testowe"
T0 = datetime(2026, 11, 17, 12, 0, 0, tzinfo=timezone.utc)
TERC = "2061011"  # gmina miejska Białystok


def setUpModule():
    logger = logging.getLogger("odbiornik")
    logger.addHandler(logging.NullHandler())
    logger.propagate = False


# ---------------------------------------------------------------------------
# Atrapy: zegar, transport, wyjście, timer
# ---------------------------------------------------------------------------

class Zegar:
    def __init__(self, chwila: datetime):
        self.chwila = chwila

    def __call__(self) -> datetime:
        return self.chwila

    def przesun(self, sekundy: float) -> None:
        self.chwila += timedelta(seconds=sekundy)


class Transport:
    """Zwraca odpowiedzi z funkcji `zrodlo(naglowki)` i zapisuje nagłówki żądań."""

    def __init__(self, zrodlo):
        self.zrodlo = zrodlo
        self.zadania = []

    def __call__(self, url, naglowki, timeout):
        self.zadania.append((url, dict(naglowki)))
        wynik = self.zrodlo(naglowki)
        if isinstance(wynik, Exception):
            raise wynik
        return wynik


class WyjscieTestowe:
    def __init__(self, przy_starcie=None, blad_startu=None):
        self.starty, self.stopy = [], []
        self.przy_starcie, self.blad_startu = przy_starcie, blad_startu

    def start(self, cid, sygnal):
        if self.przy_starcie:
            self.przy_starcie(cid)
        if self.blad_startu:
            raise self.blad_startu
        self.starty.append((cid, sygnal))

    def stop(self, cid):
        self.stopy.append(cid)


class TimerReczny:
    utworzone = []

    def __init__(self, interwal, funkcja, args=()):
        self.interwal, self.funkcja, self.args = interwal, funkcja, args
        self.daemon = False
        self.uruchomiony = self.anulowany = False
        TimerReczny.utworzone.append(self)

    def start(self):
        self.uruchomiony = True

    def cancel(self):
        self.anulowany = True

    def odpal(self):
        self.funkcja(*self.args)


class Srodowisko:
    """Katalog tymczasowy, klucz testowy i konfiguracja odbiornika."""

    def __init__(self, tryb="wykonanie", terc=(TERC,), srodowisko="demo", **dodatkowe):
        self._tmp = tempfile.TemporaryDirectory()
        self.katalog = Path(self._tmp.name)
        self.klucz = Ed25519PrivateKey.generate()
        self.kid = "test-2026"
        (self.katalog / "klucz.pem").write_text(lab.pem_publiczny(self.klucz), encoding="ascii")
        self.dane = {
            "serwer": "https://iot.example.invalid",
            "srodowisko": srodowisko,
            "wersje_profilu": ["0.1"],
            "wersje_slownika": ["2026.1"],
            "klasa_urzadzenia": "SIREN_CONTROLLER",
            "terc": list(terc),
            "klucze": [{"kid": self.kid, "plik_pem": "klucz.pem",
                        "odcisk_sha256": o.odcisk_klucza(self.klucz.public_key())}],
            "plik_stanu": "stan.json",
            "tryb": tryb,
            "okres_s": 30,
            "timeout_s": 10,
        }
        self.dane.update(dodatkowe)
        self.plik = self.katalog / "konfiguracja.json"
        self.zapisz_konfiguracje()
        self.konf = o.wczytaj_konfiguracje(self.plik)

    def zapisz_konfiguracje(self):
        self.plik.write_text(json.dumps(self.dane), encoding="utf-8")

    def zamknij(self):
        self._tmp.cleanup()

    def inicjalizuj_pusty(self):
        o.zapisz_stan(o.Stan(utworzono="test"), self.konf.plik_stanu)

    def stan(self) -> o.Stan:
        return o.wczytaj_stan(self.konf.plik_stanu)

    def feed(self, teraz, komendy=(), **kwargs) -> dict:
        return lab.podpisz(lab.zbuduj_feed(teraz=teraz, komendy=copy.deepcopy(list(komendy)), **kwargs),
                           self.klucz, self.kid)

    @staticmethod
    def odpowiedz(feed=None, status=200, etag='"e"', data=None, typ="application/json; charset=utf-8",
                  dodatkowe=None) -> o.Odpowiedz:
        naglowki = {"content-type": typ}
        if etag:
            naglowki["etag"] = etag
        if data is not None:
            naglowki["date"] = email.utils.format_datetime(data, usegmt=True)
        naglowki.update(dodatkowe or {})
        cialo = json.dumps(feed).encode() if feed is not None else b""
        return o.Odpowiedz(status, naglowki, cialo)

    def serwer_feedu(self, zegar, komendy_od_czasu):
        """Transport, który przy każdym żądaniu buduje świeży, podpisany feed."""
        def zrodlo(naglowki):
            teraz = zegar()
            feed = self.feed(teraz, komendy_od_czasu(teraz))
            return self.odpowiedz(feed, etag=f'"{feed["sequence"]}"', data=teraz)
        return Transport(zrodlo)


def komenda(cid="iot-start-A", od=T0, okno_s=180, **kwargs) -> dict:
    return lab.zbuduj_komende(cid, nie_wczesniej=od, nie_pozniej=od + timedelta(seconds=okno_s),
                              terc=kwargs.pop("terc", TERC), **kwargs)


class PodstawaTestu(unittest.TestCase):
    def setUp(self):
        TimerReczny.utworzone = []
        self.srod = Srodowisko()
        self.addCleanup(self.srod.zamknij)

    def odbiornik(self, zegar, transport, wyjscie=None, srod=None, **kwargs) -> o.Odbiornik:
        srod = srod or self.srod
        return o.Odbiornik(srod.konf, transport=transport, teraz=zegar, wyjscie=wyjscie,
                           timer_factory=TimerReczny, losowosc=lambda: 0.5, **kwargs)


# ---------------------------------------------------------------------------
# Podpis i kanoniczny JSON - IOT-02, IOT-03, IOT-CONF-013..015
# ---------------------------------------------------------------------------

class TestPodpis(unittest.TestCase):
    def setUp(self):
        self.wektor = json.loads((DANE / "iot-feed-ed25519-demo.signed.json").read_text())
        self.klucz_demo = o.wczytaj_klucz_pem((DANE / "iot-feed-ed25519-demo.public.pem").read_bytes())
        self.klucze = {"iot-demo-2026": self.klucz_demo}

    def test_golden_vector_cap_alert_przechodzi(self):
        self.assertEqual(o.sprawdz_podpis(self.wektor, self.klucze), (True, "ok"))

    def test_jednoznaczny_json_i_pelny_strumien_gzip(self):
        with self.assertRaises(ValueError):
            o.wczytaj_json(b'{"signature":{"kid":"1","kid":"2"}}')
        dane = gzip.compress(b'{"sequence":1}')
        self.assertEqual(o._rozpakuj(dane, "gzip"), b'{"sequence":1}')
        for bledne in (dane[:-2], dane + dane, b"blad"):
            with self.assertRaises(o.BladSieci):
                o._rozpakuj(bledne, "gzip")

    def test_probki_produkcyjne_alarm_gov_pl_2026_12_21(self):
        konf = o.wczytaj_konfiguracje(TU / "konfiguracja.przyklad.json")
        zestaw = o.wczytaj_json((DANE / "public-key-alarm-gov-pl-2026-12-21.json").read_bytes())
        self.assertEqual(zestaw["current"]["kid"], konf.klucze[0].kid)
        self.assertEqual(o._odcisk_wpisu(zestaw["current"]), konf.klucze[0].odcisk)
        for profil, slownik in o.SLOWNIKI.items():
            with self.subTest(profil=profil):
                konf.profil_iot = profil
                konf.wersje_profilu = [profil]
                konf.wersje_slownika = [slownik]
                feed = o.wczytaj_json((DANE / f"feed-{profil}-alarm-gov-pl-2026-12-21.json").read_bytes())
                teraz = o.czas_iso(feed["generatedAt"])
                ocena = o.ocen_feed(feed, o.Stan(), konf, teraz)
                self.assertTrue(ocena.przyjety, ocena.powod)
                self.assertEqual(len(feed["eventWindow"]), 8)
                self.assertFalse(ocena.do_uruchomienia)
                koniec = o.czas_iso(feed["feedExpiresAt"])
                self.assertEqual(o.ocen_feed(feed, o.Stan(), konf, koniec).powod, "feed_wygasl")
                feed["eventWindow"].clear()
                self.assertEqual(o.ocen_feed(feed, o.Stan(), konf, teraz).powod, "podpis_niepoprawny")

    def test_probka_archiwalna_alarm_soia_2026_11_17_przechodzi(self):
        feed = json.loads((DANE / "feed-alarm-soia-2026-11-17.json").read_text())
        zestaw = json.loads((DANE / "public-key-alarm-soia-2026-11-17.json").read_text())
        klucz = o.wczytaj_klucz_pem((DANE / "plcap-iot-soia-2026-02.pem").read_bytes())
        self.assertEqual(o.odcisk_klucza(klucz), zestaw["current"]["fingerprintSha256"])
        self.assertEqual(o.odcisk_klucza(klucz), "cbdba8255dcef3885912d6b711a56d57463ecbece9cc6af00e0381dd19a7e014")
        self.assertEqual(o.sprawdz_podpis(feed, {"plcap-iot-soia-2026-02": klucz}), (True, "ok"))

    def test_formatowanie_i_kolejnosc_kluczy_nie_maja_znaczenia(self):
        przeformatowany = json.loads(json.dumps(dict(reversed(list(self.wektor.items()))), indent=4))
        self.assertTrue(o.sprawdz_podpis(przeformatowany, self.klucze)[0])

    def test_zmiana_podpisanych_danych_jest_odrzucana(self):
        zmiany = {
            "obszar": lambda f: f["activeCommands"][0]["area"]["geocodes"][0].update(value="1465"),
            "sekwencja": lambda f: f.update(sequence=f["sequence"] + 1),
            "waznosc": lambda f: f.update(feedExpiresAt="2026-06-12T14:12:10.000Z"),
            "okno_zdarzen": lambda f: f["eventWindow"].clear(),
            "usuniecie_komendy": lambda f: f["activeCommands"].clear(),
            "dodatkowe_pole": lambda f: f.update(extra=1),
        }
        for nazwa, zmiana in zmiany.items():
            with self.subTest(nazwa):
                feed = copy.deepcopy(self.wektor)
                zmiana(feed)
                self.assertEqual(o.sprawdz_podpis(feed, self.klucze), (False, "podpis_niepoprawny"))

    def test_algorytm_zakres_kid_i_format(self):
        przypadki = {
            "niedozwolony_algorytm": lambda p: p.update(alg="none"),
            "niedozwolony_zakres_podpisu": lambda p: p.update(signedFields=["activeCommands"]),
            "nieznany_kid:obcy": lambda p: p.update(kid="obcy"),
            "zly_format_podpisu": lambda p: p.update(value="!!!"),
        }
        for oczekiwany, zmiana in przypadki.items():
            with self.subTest(oczekiwany):
                feed = copy.deepcopy(self.wektor)
                zmiana(feed["signature"])
                self.assertEqual(o.sprawdz_podpis(feed, self.klucze), (False, oczekiwany))
        bez_podpisu = copy.deepcopy(self.wektor)
        del bez_podpisu["signature"]
        self.assertEqual(o.sprawdz_podpis(bez_podpisu, self.klucze), (False, "brak_podpisu"))

    def test_podpis_innym_kluczem_pod_tym_samym_kid(self):
        feed = lab.podpisz({k: v for k, v in self.wektor.items() if k != "signature"},
                           Ed25519PrivateKey.generate(), "iot-demo-2026")
        self.assertEqual(o.sprawdz_podpis(feed, self.klucze), (False, "podpis_niepoprawny"))

    def test_nan_w_json_jest_odrzucany(self):
        with self.assertRaises(ValueError):
            o.wczytaj_json(b'{"sequence": NaN}')


# ---------------------------------------------------------------------------
# Reguła zawierania TERC - IOT-04, IOT-CONF-035..039
# ---------------------------------------------------------------------------

class TestTerc(unittest.TestCase):
    PRZYPADKI = [
        # (kod alertu, kod urządzenia, wynik) - tabele z przewodnika CAP_ALERT i instrukcji krajowej
        ("1008021", "1008021", True), ("1008", "1008021", True), ("10", "1008021", True),
        ("PL", "1008021", True), ("pl", "1008021", True),
        ("1008022", "1008021", False), ("1008032", "1008021", False), ("1465", "1008021", False),
        ("1008023", "1008024", True), ("1008023", "1008025", True), ("1008024", "1008024", True),
        ("1008025", "1008024", False), ("1008024", "1008025", False), ("1008024", "1008023", False),
        ("100802", "1008021", False),                     # IOT-CONF-036a: kod 6-cyfrowy
        ("1008021", "1008", False),                       # alert gminy nie obejmuje urządzenia powiatowego
        ("2061011", TERC, True), ("2061", TERC, True), ("20", TERC, True), ("2002", TERC, False),
        ("１０", "1008021", False), ("10 08", "1008021", False), ("", "1008021", False),
        (None, "1008021", False), ("10080211", "1008021", False), ("PL", "PL", True), ("10", "PL", False),
    ]

    def test_tabela_regul(self):
        for alert, urzadzenie, oczekiwany in self.PRZYPADKI:
            with self.subTest(alert=alert, urzadzenie=urzadzenie):
                self.assertIs(o.obszar_obejmuje(alert, urzadzenie), oczekiwany)

    def test_nazwy_geokodow(self):
        self.assertTrue(o.geokod_obejmuje({"valueName": "TERYT", "value": "2061"}, TERC))
        for nazwa in ("PL-TERYT:TERC-WOJ", "PL-TERYT:TERC-POW", "PL-TERYT:TERC-GMI"):
            self.assertTrue(o.geokod_obejmuje({"valueName": nazwa, "value": "20"}, TERC))
        # IOT-CONF-037: SIMC i ULIC pomijane, nawet przy wartości równej kodowi terenu
        for nazwa in ("PL-TERYT:SIMC", "PL-TERYT:ULIC", "PL-TERYT:powiat", "SIMC"):
            self.assertFalse(o.geokod_obejmuje({"valueName": nazwa, "value": TERC}, TERC))

    def test_wystarczy_jeden_geokod_i_jeden_kod_urzadzenia(self):
        kom = komenda()
        kom["area"]["geocodes"] = [{"valueName": "PL-TERYT:TERC-GMI", "value": "1465011"},
                                   {"valueName": "PL-TERYT:TERC-POW", "value": "2061"}]
        self.assertTrue(o.komenda_obejmuje(kom, [TERC]))
        self.assertTrue(o.komenda_obejmuje(kom, ["1008021", TERC]))
        self.assertFalse(o.komenda_obejmuje(kom, ["1008021"]))
        self.assertFalse(o.komenda_obejmuje({"area": {}}, [TERC]))


# ---------------------------------------------------------------------------
# Ocena feedu - IOT-03, IOT-06, IOT-07, IOT-09, IOT-10, IOT-CONF-010..035
# ---------------------------------------------------------------------------

class TestOcenaFeedu(unittest.TestCase):
    def setUp(self):
        self.srod = Srodowisko()
        self.addCleanup(self.srod.zamknij)

    def ocen(self, feed, teraz=T0, stan=None, konf=None):
        return o.ocen_feed(feed, stan or o.Stan(), konf or self.srod.konf, teraz)

    def test_profil_srodowisko_i_wersje(self):
        self.assertEqual(self.ocen(self.srod.feed(T0, srodowisko="production")).powod, "inne_srodowisko:production")
        self.assertEqual(self.ocen(self.srod.feed(T0, wersja_profilu="0.2")).powod,
                         "nieobslugiwana_wersja_profilu:0.2")
        self.assertEqual(self.ocen(self.srod.feed(T0, wersja_slownika="2027.1")).powod,
                         "nieobslugiwana_wersja_slownika:2027.1")
        feed = lab.zbuduj_feed(teraz=T0)
        feed["profile"] = "INNY"
        self.assertEqual(self.ocen(lab.podpisz(feed, self.srod.klucz, self.srod.kid)).powod, "inny_profil:INNY")
        feed = self.srod.feed(T0)
        del feed["eventWindow"]
        self.assertEqual(self.ocen(feed).powod, "podpis_niepoprawny")
        feed.pop("signature")
        self.assertEqual(self.ocen(lab.podpisz(feed, self.srod.klucz, self.srod.kid)).powod, "brak_pol:eventWindow")

    def test_waznosc_feedu_iot_conf_020(self):
        feed = self.srod.feed(T0)
        wygasa = o.czas_iso(feed["feedExpiresAt"])
        self.assertTrue(self.ocen(feed, wygasa - timedelta(milliseconds=1)).przyjety)
        self.assertEqual(self.ocen(feed, wygasa).powod, "feed_wygasl")

    def test_feed_z_przyszlosci_wskazuje_zly_zegar(self):
        feed = self.srod.feed(T0 + timedelta(minutes=5))
        self.assertEqual(self.ocen(feed, T0).powod, "feed_z_przyszlosci_sprawdz_zegar")

    def test_sekwencja_iot_conf_021(self):
        feed = self.srod.feed(T0)
        self.assertEqual(self.ocen(feed, stan=o.Stan(ostatnia_sekwencja=feed["sequence"])).powod, "kopia_bez_zmian")
        self.assertEqual(self.ocen(feed, stan=o.Stan(ostatnia_sekwencja=feed["sequence"] + 1)).powod,
                         "sekwencja_starsza_niz_zapisana")

    def test_obcy_klucz(self):
        feed = lab.podpisz(lab.zbuduj_feed(teraz=T0), Ed25519PrivateKey.generate(), self.srod.kid)
        self.assertEqual(self.ocen(feed).powod, "podpis_niepoprawny")

    def test_klucz_po_dacie_waznosci_nie_jest_zaufany(self):
        self.srod.dane["klucze"][0]["wazny_do"] = "2026-11-01"
        self.srod.zapisz_konfiguracje()
        konf = o.wczytaj_konfiguracje(self.srod.plik)
        self.assertEqual(self.ocen(self.srod.feed(T0), konf=konf).powod, f"nieznany_kid:{self.srod.kid}")

    def test_start_w_oknie_i_granice_iot_07(self):
        kom = komenda(od=T0)
        koniec = T0 + timedelta(seconds=180)
        self.assertEqual(len(self.ocen(self.srod.feed(T0, [kom]), T0).do_uruchomienia), 1)
        # Granica włącznie: równo actionNotAfter jeszcze wykonuje (command-timing.md).
        self.assertEqual(len(self.ocen(self.srod.feed(koniec, [kom]), koniec).do_uruchomienia), 1)
        po = koniec + timedelta(milliseconds=1)
        ocena = self.ocen(self.srod.feed(po, [kom]), po)
        self.assertEqual((ocena.do_uruchomienia, ocena.po_oknie), ([], ["iot-start-A"]))
        ocena = self.ocen(self.srod.feed(T0, [komenda(od=T0 + timedelta(seconds=60))]), T0)
        self.assertEqual([k["iotCommandId"] for k in ocena.oczekujace], ["iot-start-A"])

    def test_kwalifikacja_komend(self):
        przypadki = {
            "capStatus:Exercise": komenda(cap_status="Exercise"),
            "capStatus:Test": komenda(cap_status="Test"),
            "state:Cancelled": komenda(stan="Cancelled"),
            "inna_klasa:DISPLAY": komenda(klasa="DISPLAY"),
            "nieznana_para:START/SIREN_CANCEL_PENDING": komenda(sygnal="SIREN_CANCEL_PENDING"),
            "nieznana_para:START/SIREN_ALL_CLEAR_CONTINUOUS_3M": komenda(sygnal="SIREN_ALL_CLEAR_CONTINUOUS_3M"),
            "poza_obszarem": komenda(terc="1465011"),
        }
        for powod, kom in przypadki.items():
            with self.subTest(powod):
                ocena = self.ocen(self.srod.feed(T0, [kom]))
                self.assertTrue(ocena.przyjety)
                self.assertEqual(ocena.do_uruchomienia, [])
                self.assertEqual(ocena.pominiete, [("iot-start-A", powod)])
        simc = komenda(nazwa_geokodu="PL-TERYT:SIMC")
        self.assertEqual(self.ocen(self.srod.feed(T0, [simc])).pominiete, [("iot-start-A", "poza_obszarem")])
        niepelna = komenda()
        del niepelna["area"]
        self.assertEqual(self.ocen(self.srod.feed(T0, [niepelna])).pominiete,
                         [("iot-start-A", "komenda_niekompletna")])

    def test_urzadzenie_powiatowe_pomija_alert_gminy_i_ostrzega(self):
        with self.assertLogs("odbiornik", level="WARNING") as dziennik:
            srod = Srodowisko(terc=("2061",))
        self.addCleanup(srod.zamknij)
        self.assertIn("IOT-CONF-039a", "\n".join(dziennik.output))
        ocena = o.ocen_feed(srod.feed(T0, [komenda(terc=TERC)]), o.Stan(), srod.konf, T0)
        self.assertEqual(ocena.pominiete, [("iot-start-A", "poza_obszarem")])

    def test_obsluzona_komenda_jest_pomijana_bez_sladu(self):
        stan = o.Stan(komendy={"iot-start-A": {"decyzja": "uruchomiono"}})
        ocena = self.ocen(self.srod.feed(T0, [komenda()]), stan=stan)
        self.assertEqual((ocena.do_uruchomienia, ocena.pominiete), ([], []))

    def test_anulowanie_w_tej_samej_kopii_wyprzedza_start(self):
        start = komenda()
        anul = komenda("iot-cancel-A", typ="CANCEL_PENDING", zastepuje=["iot-start-A"], okno_s=3600)
        ocena = self.ocen(self.srod.feed(T0, [start, anul]))  # anulowanie PO starcie na liście
        self.assertEqual(ocena.do_uruchomienia, [])
        self.assertEqual(ocena.anulowane, ["iot-start-A"])
        self.assertEqual(ocena.przetworzone_anulowania, ["iot-cancel-A"])

    def test_anulowanie_oczekujacej_nieznanej_i_wykonanej_iot_10(self):
        anul = komenda("iot-cancel-A", typ="CANCEL_PENDING", zastepuje=["iot-start-A"], okno_s=3600)
        oczekujaca = o.Stan(oczekujace={"iot-start-A": {"decyzja": "oczekuje"}})
        self.assertEqual(self.ocen(self.srod.feed(T0, [anul]), stan=oczekujaca).anulowane, ["iot-start-A"])
        nieznana = self.ocen(self.srod.feed(T0, [anul]))
        self.assertEqual((nieznana.anulowane, nieznana.przetworzone_anulowania), ([], ["iot-cancel-A"]))
        wykonana = o.Stan(komendy={"iot-start-A": {"decyzja": "uruchomiono"}})
        self.assertEqual(self.ocen(self.srod.feed(T0, [anul]), stan=wykonana).anulowane, [])

    def test_horyzont_retencji_iot_conf_024(self):
        feed = self.srod.feed(T0, [komenda()])
        oczekiwany = max(o.czas_iso(feed["feedExpiresAt"]), o.czas_iso(feed["activeCommands"][0]["actionNotAfter"]),
                         o.czas_iso(feed["eventWindow"][0]["expiresAt"])) + timedelta(hours=24)
        self.assertEqual(self.ocen(feed).zachowaj_do, oczekiwany)


# ---------------------------------------------------------------------------
# Odbiornik: wykonanie, trwałość, HTTP - IOT-05..IOT-12
# ---------------------------------------------------------------------------

class TestOdbiornik(PodstawaTestu):
    def setUp(self):
        super().setUp()
        self.srod.inicjalizuj_pusty()
        self.zegar = Zegar(T0)

    def test_start_dokladnie_raz_mimo_wielu_pobran_iot_08(self):
        wyjscie = WyjscieTestowe()
        transport = self.srod.serwer_feedu(self.zegar, lambda t: [komenda()])
        odb = self.odbiornik(self.zegar, transport, wyjscie)
        for _ in range(4):
            self.assertEqual(odb.jeden_cykl(), 30)
            self.zegar.przesun(10)
        self.assertEqual(wyjscie.starty, [("iot-start-A", "SIREN_ALARM_MODULATED_3M")])
        self.assertEqual(self.srod.stan().komendy["iot-start-A"]["decyzja"], "uruchomiono")
        self.assertEqual([t.interwal for t in TimerReczny.utworzone], [180.0])

    def test_decyzja_zapisana_trwale_przed_sterowaniem(self):
        odczytane = []
        wyjscie = WyjscieTestowe(przy_starcie=lambda cid: odczytane.append(
            self.srod.stan().komendy[cid]["decyzja"]))
        self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [komenda()]), wyjscie).jeden_cykl()
        self.assertEqual(odczytane, ["w_trakcie"])

    def test_koniec_sygnalu_po_180_s(self):
        wyjscie = WyjscieTestowe()
        self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [komenda()]), wyjscie).jeden_cykl()
        TimerReczny.utworzone[0].odpal()
        self.assertEqual(wyjscie.stopy, ["iot-start-A"])
        self.assertEqual(self.srod.stan().komendy["iot-start-A"]["decyzja"], "zakonczono")

    def test_restart_nie_wznawia_alarmu_iot_08(self):
        wyjscie = WyjscieTestowe()
        transport = self.srod.serwer_feedu(self.zegar, lambda t: [komenda()])
        self.odbiornik(self.zegar, transport, wyjscie).jeden_cykl()
        # awaria procesu w trakcie sygnału, ponowny start usługi
        nowe = WyjscieTestowe()
        odb = self.odbiornik(self.zegar, transport, nowe)
        odb.przygotuj()
        self.assertEqual(nowe.stopy, ["-"])  # wyjście w stanie bezpiecznym
        self.assertEqual(self.srod.stan().komendy["iot-start-A"]["decyzja"], "wynik_nieznany")
        self.zegar.przesun(10)
        odb.jeden_cykl()
        self.assertEqual(nowe.starty, [])

    def test_tryb_obserwacji_nie_steruje_wyjsciem(self):
        srod = Srodowisko(tryb="obserwacja")
        self.addCleanup(srod.zamknij)
        srod.inicjalizuj_pusty()
        wyjscie = WyjscieTestowe()
        odb = self.odbiornik(self.zegar, srod.serwer_feedu(self.zegar, lambda t: [komenda()]), wyjscie, srod=srod)
        with self.assertLogs("odbiornik", level="WARNING") as dziennik:
            odb.jeden_cykl()
            self.zegar.przesun(10)
            odb.jeden_cykl()
        self.assertEqual(wyjscie.starty, [])
        self.assertEqual(sum("zdarzenie=OBSERWACJA" in w for w in dziennik.output), 1)
        stan = srod.stan()
        self.assertIn("iot-start-A", stan.obserwacje)
        self.assertNotIn("iot-start-A", stan.komendy)

    def test_blad_sterowania_bez_automatycznego_ponowienia_iot_11(self):
        wyjscie = WyjscieTestowe(blad_startu=RuntimeError("przekaźnik nie odpowiada"))
        odb = self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [komenda()]), wyjscie)
        odb.jeden_cykl()
        self.zegar.przesun(10)
        odb.jeden_cykl()
        rekord = self.srod.stan().komendy["iot-start-A"]
        self.assertEqual(rekord["decyzja"], "blad_sterowania")
        self.assertIn("przekaźnik", rekord["blad"])
        self.assertEqual(wyjscie.stopy, ["iot-start-A"])  # stan bezpieczny po nieudanym starcie

    def test_zbieg_dwoch_komend_nie_przedluza_sygnalu(self):
        wyjscie = WyjscieTestowe()
        druga = komenda("iot-start-B", terc="2061")
        self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [komenda(), druga]),
                       wyjscie).jeden_cykl()
        self.assertEqual(len(wyjscie.starty), 1)
        self.assertEqual(self.srod.stan().komendy["iot-start-B"]["decyzja"], "zbieg_z_aktywnym_sygnalem")

    def test_komenda_przyszla_wykonana_w_swoim_oknie(self):
        wyjscie = WyjscieTestowe()
        start = komenda(od=T0 + timedelta(seconds=60))
        odb = self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [start]), wyjscie)
        odb.jeden_cykl()
        self.assertIn("iot-start-A", self.srod.stan().oczekujace)
        self.zegar.przesun(60)
        odb.jeden_cykl()
        self.assertEqual(len(wyjscie.starty), 1)
        self.assertNotIn("iot-start-A", self.srod.stan().oczekujace)

    def test_anulowanie_oczekujacej_iot_10(self):
        wyjscie = WyjscieTestowe()
        start = komenda(od=T0 + timedelta(seconds=60))
        anul = komenda("iot-cancel-A", od=T0 + timedelta(seconds=20), okno_s=3600, typ="CANCEL_PENDING",
                       zastepuje=["iot-start-A"])
        plan = lambda t: [start] if t < T0 + timedelta(seconds=20) else [start, anul]  # noqa: E731
        odb = self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, plan), wyjscie)
        for przesuniecie in (0, 20, 40, 30):
            self.zegar.przesun(przesuniecie)
            odb.jeden_cykl()
        self.assertEqual(wyjscie.starty, [])
        self.assertEqual(self.srod.stan().komendy["iot-start-A"]["decyzja"], "anulowana")

    def test_spozniona_komenda_nie_uruchamia_syreny(self):
        wyjscie = WyjscieTestowe()
        self.zegar.przesun(300)
        self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [komenda(od=T0)]),
                       wyjscie).jeden_cykl()
        self.assertEqual(wyjscie.starty, [])
        self.assertEqual(self.srod.stan().komendy["iot-start-A"]["decyzja"], "po_oknie")

    def test_zamkniecie_uslugi_wylacza_syrene(self):
        wyjscie = WyjscieTestowe()
        odb = self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [komenda()]), wyjscie)
        odb.jeden_cykl()
        odb.zamknij()
        self.assertEqual(wyjscie.stopy, ["iot-start-A"])
        self.assertTrue(TimerReczny.utworzone[0].anulowany)
        self.assertEqual(self.srod.stan().komendy["iot-start-A"]["decyzja"], "przerwano_przy_zamknieciu")

    def test_http_304_i_warunkowe_pobranie_tylko_dla_waznej_kopii_iot_06(self):
        transport = self.srod.serwer_feedu(self.zegar, lambda t: [])
        odb = self.odbiornik(self.zegar, transport, WyjscieTestowe())
        odb.jeden_cykl()
        etag = self.srod.stan().ostatni_etag
        self.zegar.przesun(30)
        odb.jeden_cykl()
        self.assertEqual(transport.zadania[1][1].get("If-None-Match"), etag)
        przed = self.srod.konf.plik_stanu.read_bytes()
        odb.transport = Transport(lambda n: Srodowisko.odpowiedz(status=304, etag=None))
        self.assertEqual(odb.jeden_cykl(), 30)
        self.assertTrue(odb.odczyt_ok)
        self.assertEqual(self.srod.konf.plik_stanu.read_bytes(), przed)  # 304 nie przedłuża ważności
        self.zegar.przesun(120)  # zapisana kopia wygasła
        odb.jeden_cykl()
        self.assertNotIn("If-None-Match", odb.transport.zadania[-1][1])
        self.assertFalse(odb.odczyt_ok)

    def test_429_honoruje_retry_after_iot_conf_004(self):
        odb = self.odbiornik(self.zegar, Transport(lambda n: Srodowisko.odpowiedz(
            status=429, dodatkowe={"retry-after": "120"})))
        self.assertEqual(odb.jeden_cykl(), 120)

    def test_bledy_serwera_i_sieci_rosnace_odstepy(self):
        odpowiedzi = iter([Srodowisko.odpowiedz(status=503), o.BladSieci("timeout"),
                           Srodowisko.odpowiedz(status=500), Srodowisko.odpowiedz(status=503)])
        odb = self.odbiornik(self.zegar, Transport(lambda n: next(odpowiedzi)))
        self.assertEqual([odb.jeden_cykl() for _ in range(4)], [30.0, 60.0, 120.0, 120.0])

    def test_html_i_406_nie_sa_pustym_feedem(self):
        for odpowiedz in (Srodowisko.odpowiedz(feed={"a": 1}, typ="text/html"), Srodowisko.odpowiedz(status=406),
                          Srodowisko.odpowiedz(status=403), Srodowisko.odpowiedz(status=302)):
            with self.subTest(odpowiedz.status):
                odb = self.odbiornik(self.zegar, Transport(lambda n: odpowiedz))
                with self.assertLogs("odbiornik", level="ERROR"):
                    odb.jeden_cykl()
                self.assertEqual(self.srod.stan().ostatnia_sekwencja, 0)

    def test_niewiarygodny_zegar_blokuje_wykonanie(self):
        wyjscie = WyjscieTestowe()
        feed = self.srod.feed(T0, [komenda()])
        odpowiedz = Srodowisko.odpowiedz(feed, data=T0 + timedelta(minutes=5))
        odb = self.odbiornik(self.zegar, Transport(lambda n: odpowiedz), wyjscie)
        with self.assertLogs("odbiornik", level="ERROR") as dziennik:
            odb.jeden_cykl()
        self.assertIn("ZEGAR_NIEWIARYGODNY", dziennik.output[0])
        self.assertEqual((wyjscie.starty, self.srod.stan().ostatnia_sekwencja), ([], 0))

    def test_odrzucony_feed_nie_zmienia_etag_ani_sekwencji(self):
        feed = self.srod.feed(T0, srodowisko="production")
        odb = self.odbiornik(self.zegar, Transport(lambda n: Srodowisko.odpowiedz(feed, etag='"zly"', data=T0)))
        odb.jeden_cykl()
        stan = self.srod.stan()
        self.assertEqual((stan.ostatni_etag, stan.ostatnia_sekwencja), (None, 0))

    def test_retencja_nie_zeruje_sekwencji_iot_09(self):
        wyjscie = WyjscieTestowe()
        odb = self.odbiornik(self.zegar, self.srod.serwer_feedu(self.zegar, lambda t: [komenda()]), wyjscie)
        odb.jeden_cykl()
        TimerReczny.utworzone[0].odpal()
        sekwencja = self.srod.stan().ostatnia_sekwencja
        odb.transport = self.srod.serwer_feedu(self.zegar, lambda t: [])
        self.zegar.przesun(26 * 3600)
        odb.jeden_cykl()
        stan = self.srod.stan()
        self.assertEqual(stan.komendy, {})
        self.assertGreater(stan.ostatnia_sekwencja, sekwencja)

    def test_brak_stanu_nie_jest_pierwsza_instalacja(self):
        self.srod.konf.plik_stanu.unlink()
        with self.assertRaises(o.BladStanu):
            self.odbiornik(self.zegar, Transport(lambda n: None))
        self.srod.konf.plik_stanu.write_text("{uszkodzony", encoding="utf-8")
        with self.assertRaises(o.BladStanu):
            self.odbiornik(self.zegar, Transport(lambda n: None))


# ---------------------------------------------------------------------------
# Konfiguracja i inicjalizacja - IOT-12, IOT-CONF-039a, IOT-CONF-040
# ---------------------------------------------------------------------------

class TestKonfiguracja(unittest.TestCase):
    def setUp(self):
        self.srod = Srodowisko()
        self.addCleanup(self.srod.zamknij)

    def blad(self, **zmiany):
        self.srod.dane.update(zmiany)
        self.srod.zapisz_konfiguracje()
        with self.assertRaises(o.BladKonfiguracji) as kontekst:
            o.wczytaj_konfiguracje(self.srod.plik)
        return str(kontekst.exception)

    def test_niedozwolone_kody_terc(self):
        for kod in ("206101", "PL", "20610111", "", " 2061011", "２０６１０１１"):
            with self.subTest(kod=kod):
                self.blad(terc=[kod])

    def test_podmieniony_klucz_jest_wykrywany(self):
        klucze = [dict(self.srod.dane["klucze"][0], odcisk_sha256="0" * 64)]
        self.assertIn("podmiana", self.blad(klucze=klucze))

    def test_klucz_inny_niz_ed25519(self):
        pem = ec.generate_private_key(ec.SECP256R1()).public_key().public_bytes(
            Encoding.PEM, PublicFormat.SubjectPublicKeyInfo)
        (self.srod.katalog / "ec.pem").write_bytes(pem)
        self.assertIn("Ed25519", self.blad(klucze=[{"kid": "ec", "plik_pem": "ec.pem", "odcisk_sha256": "0" * 64}]))

    def test_tylko_https_poza_stanowiskiem_testowym(self):
        self.blad(serwer="http://alarm.gov.pl")
        self.blad(serwer="http://127.0.0.1:8080")
        self.blad(serwer="https://alarm.gov.pl/api/v1/iot/feed")
        self.srod.dane.update(serwer="http://127.0.0.1:8080", dopusc_http_lokalny=True)
        self.srod.zapisz_konfiguracje()
        self.assertEqual(o.wczytaj_konfiguracje(self.srod.plik).serwer, "http://127.0.0.1:8080")

    def test_literowki_i_zakresy(self):
        self.assertIn("tryby", self.blad(tryby="wykonanie"))
        self.blad(tryb="auto")
        self.blad(okres_s=300)
        self.blad(okres_s=30, timeout_s=30)
        self.blad(wyjscie={"typ": "polecenie", "start": "syrena start", "stop": ["x"]})
        self.srod.dane.pop("tryby")
        self.srod.dane.update(okres_s=30, timeout_s=10, wyjscie={"typ": "symulacja"}, tryb="obserwacja",
                              _komentarz="pola z podkreślnikiem są pomijane")
        self.srod.zapisz_konfiguracje()
        o.wczytaj_konfiguracje(self.srod.plik)

    def test_konfiguracja_przykladowa_jest_poprawna(self):
        konf = o.wczytaj_konfiguracje(TU / "konfiguracja.przyklad.json")
        self.assertEqual((konf.serwer, konf.srodowisko, konf.terc, konf.tryb),
                         ("https://alarm.gov.pl", "production", ["2061011"], "obserwacja"))
        self.assertEqual(konf.wyjscie, {"typ": "symulacja"})
        self.assertEqual(konf.profil_iot, "0.1")
        self.assertEqual(konf.klucze[0].kid, "plcap-iot-gov-2026-01")
        self.assertEqual(konf.klucze[0].odcisk, "60d70f1010bb4301a029c67db1e96d89772fff7d6c0a9464c6070dc2d0faa8eb")


class TestInicjalizacja(PodstawaTestu):
    def test_komendy_zastane_przy_inicjalizacji_nie_sa_wykonywane(self):
        zegar = Zegar(T0)
        transport = self.srod.serwer_feedu(zegar, lambda t: [komenda()])
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(o.polecenie_inicjalizuj(self.srod.konf, False, transport, zegar), 0)
            self.assertEqual(o.polecenie_inicjalizuj(self.srod.konf, False, transport, zegar), 2)
        self.assertEqual(self.srod.stan().komendy["iot-start-A"]["decyzja"], "zastana_przy_inicjalizacji")
        wyjscie = WyjscieTestowe()
        zegar.przesun(10)
        self.odbiornik(zegar, transport, wyjscie).jeden_cykl()
        self.assertEqual(wyjscie.starty, [])

    def test_ponowna_inicjalizacja_nie_obniza_sekwencji(self):
        zegar = Zegar(T0)
        o.zapisz_stan(o.Stan(ostatnia_sekwencja=10 ** 15, utworzono="x"), self.srod.konf.plik_stanu)
        przed = self.srod.konf.plik_stanu.read_bytes()
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(o.polecenie_inicjalizuj(
                self.srod.konf, True, self.srod.serwer_feedu(zegar, lambda t: []), zegar), 1)
        self.assertEqual(self.srod.stan().ostatnia_sekwencja, 10 ** 15)
        self.assertEqual(self.srod.konf.plik_stanu.read_bytes(), przed)
        self.assertFalse(list(self.srod.katalog.glob("stan.json.bak-*")))


# ---------------------------------------------------------------------------
# Koniec do końca przez HTTP: stanowisko testowe + prawdziwy urllib + program wyjścia
# ---------------------------------------------------------------------------

class TestStanowiskoTestowe(unittest.TestCase):
    def uruchom_stanowisko(self, scenariusz="start", terc=TERC, **kwargs):
        klucz = Ed25519PrivateKey.generate()
        kid = "lab-test"
        t0 = datetime.now(timezone.utc)
        stanowisko = lab.StanowiskoTestowe(klucz, kid, lab.Scenariusz(scenariusz, terc, t0), **kwargs)
        serwer = stanowisko.serwer()
        threading.Thread(target=serwer.serve_forever, daemon=True).start()
        self.addCleanup(serwer.server_close)
        self.addCleanup(serwer.shutdown)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        katalog = Path(tmp.name)
        plik = lab.zapisz_konfiguracje_odbiornika(katalog, klucz, kid, serwer.server_address[1], terc, "wykonanie")
        return stanowisko, katalog, plik

    def test_alarm_od_publikacji_do_konca_sygnalu(self):
        stanowisko, katalog, plik = self.uruchom_stanowisko()
        dane = json.loads(plik.read_text())
        znaczniki = katalog / "przekaznik.log"
        program = ("import os,sys; open(sys.argv[1],'a').write(sys.argv[2]+' '+"
                   "os.environ['IOT_COMMAND_ID']+'\\n')")
        dane["wyjscie"] = {"typ": "polecenie", "timeout_s": 10,
                           "start": [sys.executable, "-c", program, str(znaczniki), "START"],
                           "stop": [sys.executable, "-c", program, str(znaczniki), "STOP"]}
        plik.write_text(json.dumps(dane), encoding="utf-8")
        with self.assertLogs("odbiornik", level="INFO"):
            konf = o.wczytaj_konfiguracje(plik)
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(o.polecenie_sprawdz(konf), 0)
            o.zapisz_stan(o.Stan(utworzono="test"), konf.plik_stanu)
            odb = o.Odbiornik(konf, czas_sygnalu_s=0.3)
            odb.przygotuj()
            odb.jeden_cykl()
            odb.jeden_cykl()  # ta sama komenda w kolejnej odpowiedzi (304 albo kopia bez zmian)
            for _ in range(50):
                if konf.plik_stanu.exists() and o.wczytaj_stan(konf.plik_stanu).komendy.get(
                        next(iter(o.wczytaj_stan(konf.plik_stanu).komendy), ""), {}).get("decyzja") == "zakonczono":
                    break
                time.sleep(0.05)
        wiersze = znaczniki.read_text().splitlines()
        cid = [w.split()[1] for w in wiersze if w.startswith("START")]
        self.assertEqual(len(cid), 1)
        self.assertTrue(cid[0].startswith("iot-start-PL-CAP-LAB-"))
        self.assertEqual(wiersze[0], "STOP -")  # stan bezpieczny przy starcie usługi
        self.assertEqual(wiersze[-1], f"STOP {cid[0]}")
        self.assertEqual(o.wczytaj_stan(konf.plik_stanu).komendy[cid[0]]["decyzja"], "zakonczono")
        self.assertTrue(all(z == "/api/v1/iot/feed" or z.startswith("/api/v1/iot/") for z in stanowisko.zadania))

    def test_naglowek_accept_i_406_iot_conf_002(self):
        _, _, plik = self.uruchom_stanowisko("pusty")
        with self.assertLogs("odbiornik", level="WARNING"):
            konf = o.wczytaj_konfiguracje(plik)
        odpowiedz = o.pobierz(konf.adres(o.SCIEZKA_FEED), {"Accept": "text/html"}, 5)
        self.assertEqual(odpowiedz.status, 406)
        self.assertEqual(o.pobierz(konf.adres(o.SCIEZKA_FEED), o.naglowki_zadania(), 5).status, 200)

    def test_scenariusze_negatywne_nie_uruchamiaja_syreny(self):
        for scenariusz, terc in (("obcy-teren", TERC), ("simc", TERC), ("cwiczenie", TERC),
                                 ("powiat-dla-gminy", "2061")):
            with self.subTest(scenariusz):
                _, _, plik = self.uruchom_stanowisko(scenariusz, terc=terc)
                with self.assertLogs("odbiornik", level="INFO") as dziennik:
                    konf = o.wczytaj_konfiguracje(plik)
                    o.zapisz_stan(o.Stan(utworzono="test"), konf.plik_stanu)
                    wyjscie = WyjscieTestowe()
                    o.Odbiornik(konf, wyjscie=wyjscie).jeden_cykl()
                self.assertEqual(wyjscie.starty, [])
                self.assertTrue(any("KOMENDA_POMINIETA" in w for w in dziennik.output))

    def test_429_ze_stanowiska(self):
        _, _, plik = self.uruchom_stanowisko("pusty", kod_bledu=429, liczba_bledow=1)
        with self.assertLogs("odbiornik", level="WARNING") as dziennik:
            konf = o.wczytaj_konfiguracje(plik)
            o.zapisz_stan(o.Stan(utworzono="test"), konf.plik_stanu)
            odb = o.Odbiornik(konf)
            odb.jeden_cykl()
            odb.jeden_cykl()
        self.assertTrue(any("HTTP_429" in w for w in dziennik.output))
        self.assertGreater(o.wczytaj_stan(konf.plik_stanu).ostatnia_sekwencja, 0)


class TestProfil02(unittest.TestCase):
    def setUp(self):
        self.srod = Srodowisko(profil_iot="0.2", wersje_profilu=["0.2"], wersje_slownika=["2026.2"])
        self.addCleanup(self.srod.zamknij)
        self.konf = self.srod.konf
        self.zegar = Zegar(T0)
        self.wyj = WyjscieTestowe()
        self.odp = self.srod.odpowiedz(status=503)
        self.transport = Transport(lambda naglowki: self.odp)
        o.zapisz_stan(o.Stan(strumien=self.konf.strumien), self.konf.plik_stanu)
        self.odb = self.odbiornik()

    def odbiornik(self):
        return o.Odbiornik(self.konf, teraz=self.zegar, transport=self.transport,
                          timer_factory=TimerReczny, wyjscie=self.wyj)

    def odwolanie(self, cid="odwolanie", **kwargs):
        return dict(komenda(cid, typ="ALL_CLEAR", sygnal=o.SYGNAL_ODWOLANIA, okno_s=300, **kwargs),
                    announcedCommandId="iot-start-A")

    def test_relacja_odwolania_jest_wymagana_tylko_dla_all_clear(self):
        brak = self.odwolanie()
        del brak["announcedCommandId"]
        for bledna in (brak, dict(brak, announcedCommandId=""), self.odwolanie(zastepuje=["iot-start-A"]),
                       dict(komenda("inny"), announcedCommandId="iot-start-A")):
            with self.subTest(bledna=bledna):
                self.publikuj([komenda(), bledna], 1)
                self.assertEqual(self.srod.stan().ostatnia_sekwencja, 0)
                self.assertEqual(self.wyj.starty, [])

    def publikuj(self, lista, seq, **kwargs):
        feed = self.srod.feed(self.zegar(), lista, wersja_profilu="0.2", wersja_slownika="2026.2",
                              sekwencja=seq, **kwargs)
        self.odp = self.srod.odpowiedz(feed, etag=f'"{seq}"')
        self.odb.jeden_cykl()
        return feed

    def test_sciezki_i_wspolny_klucz(self):
        self.assertTrue(self.konf.adres(o.SCIEZKA_FEED).endswith("/iot/0.2/feed"))
        self.assertTrue(self.konf.adres(o.SCIEZKA_PROFIL).endswith("/iot/0.2/profile"))
        self.assertTrue(self.konf.adres(o.SCIEZKA_SLOWNIKI).endswith("/iot/0.2/dictionaries"))
        self.assertTrue(self.konf.adres(o.SCIEZKA_KLUCZ).endswith("/iot/public-key"))

    def test_wektor_producenta(self):
        feed = json.loads((DANE / "iot-feed-0.2-all-clear.ed25519-demo.signed.json").read_bytes())
        self.konf.terc = ["1408011"]
        pub = o.wczytaj_klucz_pem((DANE / "iot-feed-ed25519-demo.public.pem").read_bytes())
        self.konf.klucze = [o.ZaufanyKlucz(feed["signature"]["kid"], pub, o.odcisk_klucza(pub))]
        self.zegar.chwila = o.czas_iso(feed["generatedAt"])
        self.odp = self.srod.odpowiedz(feed)
        self.odb.jeden_cykl()
        self.assertEqual(self.wyj.starty, [(feed["activeCommands"][0]["iotCommandId"], o.SYGNAL_ODWOLANIA)])
        self.assertEqual(TimerReczny.utworzone[-1].interwal, 180)
        self.assertEqual(self.srod.stan().strumien, "demo|0.2|2026.2")

    def test_blad_integralnosci_odrzuca_cala_kope(self):
        odwolanie = self.odwolanie()
        for zmiana in ({"iotCommandId": ""}, {"actionNotAfter": "blad"},
                       {"actionNotAfter": o.iso(T0 - timedelta(seconds=1))},
                       {"actionNotAfter": o.iso(T0 + timedelta(seconds=299))}):
            with self.subTest(zmiana=zmiana):
                obca = self.odwolanie("obca", terc="02")
                obca.update(zmiana)
                self.publikuj([odwolanie, obca], 42)
                self.assertEqual(self.wyj.starty, [])
                self.assertEqual(self.srod.stan().ostatnia_sekwencja, 0)
        self.publikuj([odwolanie], 42)
        self.assertEqual(len(self.wyj.starty), 1)

    def test_nieadresowane_nie_zuzywaja_id(self):
        puste = komenda("puste")
        puste["area"]["geocodes"] = []
        obce = komenda("obce", klasa="inna")
        nieznane = komenda("nieznane", sygnal="nieznany")
        self.publikuj([puste, obce, nieznane, self.odwolanie()], 12)
        self.assertEqual(set(self.srod.stan().komendy), {"odwolanie"})
        self.assertEqual(self.wyj.starty, [("odwolanie", o.SYGNAL_ODWOLANIA)])

    def test_zajety_tor_304_i_restart_bez_powtornej_emisji(self):
        self.publikuj([komenda("pierwsza")], 1)
        przed = self.konf.plik_stanu.read_bytes()
        self.publikuj([self.odwolanie()], 2, waznosc_s=240)
        self.assertEqual(przed, self.konf.plik_stanu.read_bytes())
        self.assertEqual(len(self.wyj.starty), 1)
        TimerReczny.utworzone[-1].odpal()
        self.zegar.przesun(180)
        self.odp = self.srod.odpowiedz(status=304)
        self.odb.jeden_cykl()
        self.odb.sprawdz_odroczenie()
        self.assertEqual(self.transport.zadania[-1][1]["If-None-Match"], '"2"')
        self.assertEqual(self.wyj.starty[-1], ("odwolanie", o.SYGNAL_ODWOLANIA))
        self.assertEqual(self.srod.stan().ostatnia_sekwencja, 2)
        self.odb = self.odbiornik()
        self.odb.przygotuj()
        self.publikuj([self.odwolanie()], 3)
        self.assertEqual(len(self.wyj.starty), 2)

    def test_po_zwolnieniu_toru_ponowna_ocena_okna(self):
        self.publikuj([komenda("pierwsza")], 1)
        self.publikuj([self.odwolanie()], 2, waznosc_s=400)
        TimerReczny.utworzone[-1].odpal()
        self.zegar.przesun(301)
        self.odp = self.srod.odpowiedz(status=304)
        with self.assertLogs("odbiornik", level="INFO") as logi:
            self.odb.jeden_cykl()
            self.odb.sprawdz_odroczenie()
        self.assertTrue(any("po_oknie" in wpis for wpis in logi.output))
        self.assertEqual(len(self.wyj.starty), 1)

    def test_start_180_s_a_potem_odwolanie_wciagane_z_nowszych_kopii(self):
        odwolanie = self.odwolanie()
        self.publikuj([komenda("a"), odwolanie], 1)
        for seq in range(2, 8):
            self.zegar.przesun(30)
            self.publikuj([odwolanie], seq)
            self.odb.sprawdz_odroczenie()
        TimerReczny.utworzone[-1].odpal()
        self.odb.sprawdz_odroczenie()
        self.assertEqual(self.wyj.starty, [("a", "SIREN_ALARM_MODULATED_3M"), ("odwolanie", o.SYGNAL_ODWOLANIA)])

    def test_zmieniona_komenda_nie_odswieza_zlecenia(self):
        odwolanie = self.odwolanie()
        self.publikuj([komenda("a"), odwolanie], 1)
        self.zegar.przesun(40)
        zmieniona = copy.deepcopy(odwolanie)
        zmieniona["announcedCommandId"] = "inne-zdarzenie"
        self.publikuj([zmieniona], 2)
        self.zegar.przesun(21)
        TimerReczny.utworzone[-1].odpal()
        self.odb.sprawdz_odroczenie()
        self.assertEqual(len(self.wyj.starty), 1)

    def test_anulowanie_przejetego_startu_przed_fizycznym_wyjsciem(self):
        self.publikuj([komenda("a"), komenda("b")], 1)
        self.publikuj([komenda("anuluj", typ=o.CANCEL_PENDING, zastepuje=["b"])], 2)
        TimerReczny.utworzone[-1].odpal()
        self.odb.sprawdz_odroczenie()
        self.assertEqual([cid for cid, _ in self.wyj.starty], ["a"])
        self.assertEqual(self.srod.stan().komendy["b"]["decyzja"], "anulowana")

    def test_caly_stan_partii_trwaly_przed_pierwszym_adapterem(self):
        odczyty = []
        def przy_starcie(cid):
            stan = self.srod.stan()
            odczyty.append((cid, stan.ostatnia_sekwencja, stan.ostatni_etag,
                            {k: v["decyzja"] for k, v in stan.komendy.items()}))
        self.wyj.przy_starcie = przy_starcie
        self.publikuj([self.odwolanie(), komenda("a")], 2)
        self.assertEqual(odczyty[0][0:2], ("a", 2))
        self.assertIsNotNone(odczyty[0][2])
        self.assertEqual(odczyty[0][3], {"odwolanie": "w_trakcie", "a": "w_trakcie"})
        self.odp = self.srod.odpowiedz(status=503, dodatkowe={"retry-after": "7300"})
        self.assertEqual(self.odb.jeden_cykl(), 7300)
        TimerReczny.utworzone[-1].odpal()
        self.odb.sprawdz_odroczenie()
        self.assertEqual(len(self.wyj.starty), 1)
        self.assertEqual(self.srod.stan().komendy["odwolanie"]["decyzja"], "kanal_niedostepny_przed_wyjsciem")

    def test_304_i_zajety_tor_nie_zmieniaja_kursora(self):
        self.wyj.tor_zajety = lambda: True
        przed = self.konf.plik_stanu.read_bytes()
        self.publikuj([], 1)
        self.assertEqual(self.konf.plik_stanu.read_bytes(), przed)
        self.wyj.tor_zajety = lambda: False
        self.odp = self.srod.odpowiedz(status=304)
        self.odb.jeden_cykl()
        self.assertEqual(self.konf.plik_stanu.read_bytes(), przed)
        self.odb.sprawdz_odroczenie()
        self.assertEqual(self.srod.stan().ostatnia_sekwencja, 1)

    def test_wersja_stanu_1_bez_historii_odmawia_rozruchu(self):
        dane = o.Stan().do_json()
        del dane["komendy"]
        with self.assertRaises(o.BladStanu):
            o.Stan.z_json(dane)

    def test_kolejnosc_i_tombstone_po_retencji(self):
        k = self.odwolanie()
        self.publikuj([k, komenda("a")], 1, waznosc_s=500)
        self.assertEqual(self.wyj.starty, [("a", "SIREN_ALARM_MODULATED_3M")])
        TimerReczny.utworzone[-1].odpal()
        self.odp = self.srod.odpowiedz(status=304)
        self.odb.jeden_cykl()
        self.odb.sprawdz_odroczenie()
        self.assertEqual(self.wyj.starty[-1], ("odwolanie", o.SYGNAL_ODWOLANIA))
        self.assertEqual(o.czas_iso(self.srod.stan().komendy["odwolanie"]["zachowaj_do"]),
                         T0 + timedelta(seconds=300 + 180, days=1))
        TimerReczny.utworzone[-1].odpal()
        self.zegar.przesun(86400 + 480)
        self.publikuj([], 2)
        self.assertEqual(self.srod.stan().tombstones, {"a", "odwolanie"})
        self.odb = self.odbiornik()
        self.publikuj([self.odwolanie(od=self.zegar())], 3)
        self.assertEqual(len(self.wyj.starty), 2)

    def test_zewnetrzny_tor_bez_zmiany_stanu(self):
        self.wyj.tor_zajety = lambda: True
        przed = self.konf.plik_stanu.read_bytes()
        self.publikuj([self.odwolanie()], 1)
        self.assertEqual(self.konf.plik_stanu.read_bytes(), przed)
        self.assertFalse(self.wyj.starty)
        self.wyj.tor_zajety = lambda: False
        self.odp = self.srod.odpowiedz(status=304)
        self.odb.jeden_cykl()
        self.odb.sprawdz_odroczenie()
        self.assertEqual(self.wyj.starty, [("odwolanie", o.SYGNAL_ODWOLANIA)])

    def test_obcy_profil_pod_ta_sama_sciezka_bez_zmiany_stanu(self):
        przed = self.konf.plik_stanu.read_bytes()
        self.odp = self.srod.odpowiedz(self.srod.feed(T0, [komenda()]))
        self.odb.jeden_cykl()
        self.assertEqual(self.konf.plik_stanu.read_bytes(), przed)
        self.assertFalse(self.wyj.starty)

    def test_kancelowanie_wspolnej_kopii_poprzedza_alarm_i_odwolanie(self):
        cancel = komenda("anuluj", typ=o.CANCEL_PENDING, zastepuje=["a"])
        self.publikuj([self.odwolanie(), komenda("a"), cancel], 1)
        self.assertEqual(self.wyj.starty, [("odwolanie", o.SYGNAL_ODWOLANIA)])
        self.assertEqual(self.srod.stan().komendy["a"]["decyzja"], "anulowana")

    def test_limity_id_bajtow_i_ostrzezenie(self):
        from unittest.mock import patch
        for parametr, limit in (("LIMIT_ID", 1), ("LIMIT_BAJTOW_ID", 7)):
            przed = self.konf.plik_stanu.read_bytes()
            with patch.object(o, parametr, limit), self.assertLogs("odbiornik", level="WARNING") as logi:
                self.publikuj([komenda("a"), self.odwolanie("b")], 1)
            self.assertTrue(any("capacity-exceeded" in w for w in logi.output))
            self.assertEqual(self.konf.plik_stanu.read_bytes(), przed)
        self.assertEqual(self.wyj.starty, [])
        with patch.object(o, "LIMIT_ID", 5), self.assertLogs("odbiornik", level="WARNING") as logi:
            self.assertTrue(o._jest_pojemnosc(self.srod.stan(), ["a", "b", "c", "d"]))
        self.assertTrue(any("POJEMNOSC_HISTORII" in w for w in logi.output))

    def test_nie_ma_cichej_zmiany_strumienia(self):
        self.konf.srodowisko = "production"
        with self.assertRaises(o.BladStanu):
            self.odbiornik()


class TestPoprawkiReferencji(PodstawaTestu):
    def test_waznosc_po_transporcie_i_przed_wyjsciem(self):
        zegar = Zegar(T0)
        self.srod.inicjalizuj_pusty()
        wyj = WyjscieTestowe()
        feed = self.srod.feed(T0, [komenda()], waznosc_s=2)
        def odbierz(_):
            zegar.przesun(3)
            return self.srod.odpowiedz(feed)
        odb = self.odbiornik(zegar, Transport(odbierz), wyj)
        odb.jeden_cykl()
        self.assertEqual(self.srod.stan().ostatnia_sekwencja, 0)
        self.assertFalse(wyj.starty)
        zegar.chwila = T0
        odb.transport = Transport(lambda n: self.srod.odpowiedz(feed))
        zapisz = odb._zapisz
        def wolny_zapis():
            zapisz()
            zegar.przesun(3)
        odb._zapisz = wolny_zapis
        odb.jeden_cykl()
        self.assertFalse(wyj.starty)

    def test_niezgodny_odcisk_nie_zapisuje_klucza(self):
        dane = {"environment": "demo", "alg": "Ed25519", "previous": [],
                "current": {"kid": "test-pem", "publicKeyPem": lab.pem_publiczny(self.srod.klucz),
                            "fingerprintSha256": "0" * 64}}
        folder = self.srod.katalog / "klucze"
        transport = Transport(lambda _: self.srod.odpowiedz(dane))
        with contextlib.redirect_stdout(io.StringIO()):
            kod = o.polecenie_klucz("https://example.invalid", folder, transport=transport, teraz=Zegar(T0))
        self.assertEqual(kod, 1)
        self.assertFalse(folder.exists())

    def test_odrzucenie_obcego_anulowania(self):
        kom = komenda(od=T0 + timedelta(seconds=15))
        stan = o.Stan(oczekujace={"iot-start-A": {"decyzja": "oczekuje"}})
        for terc in ("02", ""):
            anul = komenda("anuluj", typ=o.CANCEL_PENDING, terc=terc, zastepuje=["iot-start-A"])
            ocena = o.ocen_feed(self.srod.feed(T0, [kom, anul]), stan, self.srod.konf, T0)
            self.assertEqual((ocena.anulowane, ocena.przetworzone_anulowania), ([], []))

    def test_cwiczebne_anulowanie_pozostawia_start_oczekujacy(self):
        start = komenda(od=T0 + timedelta(seconds=15))
        anul = komenda("anuluj", typ=o.CANCEL_PENDING, cap_status="Exercise", zastepuje=["iot-start-A"])
        ocena = o.ocen_feed(self.srod.feed(T0, [start, anul]), o.Stan(), self.srod.konf, T0)
        self.assertEqual(ocena.przetworzone_anulowania, [])
        self.assertEqual([k["iotCommandId"] for k in ocena.oczekujace], [start["iotCommandId"]])

    def test_wymuszenie_nie_traci_stanu_gdy_http_zawiedzie(self):
        self.srod.inicjalizuj_pusty()
        plik = self.srod.konf.plik_stanu
        przed = plik.read_bytes()
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(o.polecenie_inicjalizuj(self.srod.konf, True,
                             Transport(lambda _: self.srod.odpowiedz(status=503))), 1)
        self.assertEqual(plik.read_bytes(), przed)
        with o._zablokuj(plik), self.assertRaises(o.BladStanu):
            o.polecenie_inicjalizuj(self.srod.konf, True)

    def test_retry_after_i_blad_off_blokuja_kolejny_start(self):
        self.assertEqual(o._retry_after("7200", T0), 7200)
        class AwariaStop(WyjscieTestowe):
            def stop(self, cid):
                raise RuntimeError("lokalna atrapa OFF")
        wyj = AwariaStop()
        ctrl = o.SterownikSyreny(wyj, 180, TimerReczny)
        ctrl.uruchom("a", "alarm")
        TimerReczny.utworzone[-1].odpal()
        with self.assertRaisesRegex(RuntimeError, "OFF"):
            ctrl.uruchom("b", "alarm")
        with self.assertRaisesRegex(RuntimeError, "OFF"):
            ctrl.stan_bezpieczny()
        self.assertEqual(len(wyj.starty), 1)

    def test_rozlaczne_strumienie_i_konfiguracja_sprzetu(self):
        oryginal = self.srod.dane.copy()
        for pola in ({"profil_iot": "0.3"}, {"klasa_urzadzenia": "inne"}, {"srodowisko": "inne"},
                     {"wersje_profilu": ["0.1", "0.2"]}, {"profil_iot": "0.2", "wersje_slownika": ["2026.1"]},
                     {"profil_iot": "0.2", "wersje_profilu": ["0.2"], "wersje_slownika": ["2026.2"],
                      "wyjscie": {"typ": "polecenie", "start": ["start"], "stop": ["stop"]}}):
            with self.subTest(pola=pola):
                self.srod.dane = dict(oryginal, **pola)
                self.srod.zapisz_konfiguracje()
                with self.assertRaises(o.BladKonfiguracji):
                    o.wczytaj_konfiguracje(self.srod.plik)
        self.srod.dane = dict(oryginal, profil_iot="0.2")
        del self.srod.dane["wersje_profilu"], self.srod.dane["wersje_slownika"]
        self.srod.zapisz_konfiguracje()
        self.assertEqual(o.wczytaj_konfiguracje(self.srod.plik).strumien, "demo|0.2|2026.2")

    def test_blokada_po_bledzie_start_i_stop(self):
        class PodwojnaAwaria(WyjscieTestowe):
            def stop(self, cid):
                raise RuntimeError("usterka STOP")
        wyj = PodwojnaAwaria(blad_startu=RuntimeError("usterka START"))
        ctrl = o.SterownikSyreny(wyj, 180, TimerReczny)
        with self.assertRaisesRegex(RuntimeError, "START"):
            ctrl.uruchom("a", "alarm")
        with self.assertRaisesRegex(RuntimeError, "OFF"):
            ctrl.uruchom("b", "alarm")
        self.assertTrue(ctrl.tor_zajety())

    def test_adapter_odwolania_ma_odrebne_wywolanie(self):
        adapter = o.WyjsciePolecenie(["alarm"], ["cisza"], 10, ["odwolanie"])
        log = []
        adapter._wykonaj = lambda argv, cid, sygnal: log.append(argv)
        adapter.start("c", o.SYGNAL_ODWOLANIA)
        adapter.start("a", "SIREN_ALARM_MODULATED_3M")
        self.assertEqual(log, [["odwolanie"], ["alarm"]])


@unittest.skipUnless(os.environ.get("ODBIORNIK_TEST_ZYWY") == "1", "ustaw ODBIORNIK_TEST_ZYWY=1 (sieć)")
class TestZywySerwer(unittest.TestCase):
    """IOT-01 na żywym alarm.gov.pl - wyłącznie odczyt GET, bez stanu i bez wyjść."""

    def test_sprawdz_z_konfiguracja_przykladowa(self):
        konf = o.wczytaj_konfiguracje(TU / "konfiguracja.przyklad.json")
        wyjscie = io.StringIO()
        with contextlib.redirect_stdout(wyjscie):
            kod = o.polecenie_sprawdz(konf)
        self.assertEqual(kod, 0, wyjscie.getvalue())

    def test_klucz(self):
        with contextlib.redirect_stdout(io.StringIO()) as wyjscie:
            self.assertEqual(o.polecenie_klucz("https://alarm.gov.pl", None), 0)
        self.assertIn("plcap-iot-gov-2026-01", wyjscie.getvalue())


if __name__ == "__main__":
    unittest.main()
