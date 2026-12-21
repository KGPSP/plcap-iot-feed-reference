"""Porównanie obu klientów przez lokalny HTTP, bez Internetu i bez wyjść sprzętowych."""
import gzip
import json
import subprocess
import sys
import tempfile
import threading
import unittest
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from sprawdz_produkcje import PROFILE, PROGRAMY, ROOT, przygotuj
sys.path.insert(0, str(ROOT / "odbiornik"))
import stanowisko_testowe as lab
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey


class Odpowiedz(BaseHTTPRequestHandler):
    def date_time_string(self, timestamp=None):
        return super().date_time_string(0 if self.server.stara_data else timestamp)

    def do_GET(self):
        serwer = self.server
        serwer.zadania.append((self.path, self.headers.get("If-None-Match")))
        dane = serwer.dane.get(self.path)
        kod = serwer.status if dane else 404
        self.send_response(kod)
        self.send_header("Content-Type", serwer.typ)
        self.send_header("ETag", '"kopia"')
        if serwer.gzip:
            self.send_header("Content-Encoding", "gzip")
        self.end_headers()
        if kod == 200:
            tresc = json.dumps(dane).encode()
            self.wfile.write(gzip.compress(tresc) if serwer.gzip else tresc)

    def log_message(self, format, *args):
        pass


class TestCLI(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.http = HTTPServer(("127.0.0.1", 0), Odpowiedz)
        self.addCleanup(self.http.server_close)
        self.http.zadania = []
        self.http.typ = "application/json; charset=utf-8"
        self.http.status = 200
        watek = threading.Thread(target=self.http.serve_forever, args=(0.05,), daemon=True)
        watek.start()
        self.addCleanup(watek.join)
        self.addCleanup(self.http.shutdown)
        self.adres = f"http://127.0.0.1:{self.http.server_port}"
        self.klucz = Ed25519PrivateKey.generate()
        self.teraz = datetime.now(timezone.utc)
        self.lab = lab.StanowiskoTestowe(self.klucz, "lab", lab.Scenariusz("start", "2061011", self.teraz, 3600))
        self.klucze = "/api/v1/iot/public-key"
        self.baza = "/api/v1/iot/0.2"
        self.feed = self.baza + "/feed"
        self.resetuj()

    def resetuj(self):
        self.http.dane = {p: json.loads(self.lab.zasob(p, self.teraz)) for p in
                          (self.klucze, self.baza + "/dictionaries", self.baza + "/profile", self.feed)}
        self.http.status = 200
        self.http.typ = "application/json"
        self.http.gzip = False
        self.http.stara_data = False

    def konfiguracja(self, jezyk):
        folder = self.root / jezyk
        folder.mkdir(exist_ok=True)
        return lab.zapisz_konfiguracje_odbiornika(folder, self.klucz, "lab", self.http.server_port,
                                                  "2061011", "obserwacja", "0.2")

    def sprawdz_kod(self, jezyk, kod, *argumenty):
        wynik = subprocess.run(PROGRAMY[jezyk][1] + list(argumenty), capture_output=True, text=True, timeout=12)
        self.assertEqual(wynik.returncode, kod, wynik.stdout + wynik.stderr)
        self.assertNotIn("Traceback", wynik.stderr)
        return wynik.stdout + wynik.stderr

    def test_bezpieczne_kopie_konfiguracji(self):
        sciezki = set()
        for jezyk in PROGRAMY:
            for profil in PROFILE:
                _, plik, stan = przygotuj(self.root, jezyk, profil)
                dane = json.loads(plik.read_bytes())
                self.assertEqual(dane["serwer"], "https://alarm.gov.pl")
                self.assertEqual(dane["profil_iot"], profil)
                self.assertEqual(dane["tryb"], "obserwacja")
                self.assertEqual(dane["wyjscie"], {"typ": "symulacja"})
                self.assertEqual(Path(dane["plik_stanu"]), stan)
                self.assertEqual(stan.parent.parent, self.root)
                self.assertTrue(Path(dane["klucze"][0]["plik_pem"]).is_file())
                sciezki.add(stan)
        self.assertEqual(len(sciezki), 4)

    def test_metadane_i_odcisk_porownywane_z_konfiguracja(self):
        drugi = Ed25519PrivateKey.generate()
        for jezyk in PROGRAMY:
            cfg = self.konfiguracja(jezyk)
            self.resetuj()
            self.sprawdz_kod(jezyk, 0, "sprawdz", "-k", cfg)
            for zasob, zmiany in (
                (self.baza + "/profile", {"readOnly": False}),
                (self.baza + "/profile", {"deviceClasses": []}),
                (self.baza + "/dictionaries", {"signalCodes": ["SIREN_ALARM_MODULATED_3M", "SIREN_CANCEL_PENDING"]}),
                (self.klucze, {"environment": "production"}),
                (self.klucze, {"alg": "inne"}),
                ("current", {"fingerprintSha256": "0" * 64}),
                ("current", {"publicKeyPem": lab.pem_publiczny(drugi),
                             "fingerprintSha256": lab.odcisk_klucza(drugi.public_key())}),
                ("current", {"retiresAt": "2000-01-01"}),
            ):
                with self.subTest(jezyk=jezyk, zasob=zasob, pola=list(zmiany)):
                    self.resetuj()
                    d = self.http.dane
                    wpis = d[self.klucze]["current"] if zasob == "current" else d[zasob]
                    wpis.update(zmiany)
                    wynik = self.sprawdz_kod(jezyk, 1, "sprawdz", "-k", cfg)
                    self.assertIn("[BŁĄD]", wynik)
                    self.assertIn("[ OK ] weryfikacja feedu", wynik)
                    self.assertFalse((cfg.parent / "stan-lab.json").exists())

    def test_klucz_nie_nadpisuje_i_nie_zapisuje_niezgodnego_pem(self):
        for jezyk in PROGRAMY:
            with self.subTest(jezyk=jezyk):
                folder = self.root / jezyk
                plik = folder / "lab.pem"
                args = ["klucz", "--serwer", self.adres, "--zapisz-do", folder]
                self.resetuj()
                self.http.dane[self.klucze]["current"]["fingerprintSha256"] = "0" * 64
                self.sprawdz_kod(jezyk, 1, *args)
                self.assertFalse(plik.exists())
                self.resetuj()
                self.sprawdz_kod(jezyk, 0, *args)
                self.assertEqual(plik.read_text().strip(), lab.pem_publiczny(self.klucz).strip())
                self.sprawdz_kod(jezyk, 0, *args)
                plik.write_text("zachowaj")
                self.sprawdz_kod(jezyk, 1, *args)
                self.assertEqual(plik.read_text(), "zachowaj")

    def test_stan_nalezy_do_jednego_serwera_takze_przy_wymuszeniu(self):
        for jezyk in PROGRAMY:
            with self.subTest(jezyk=jezyk):
                cfg = self.konfiguracja(jezyk)
                self.sprawdz_kod(jezyk, 0, "inicjalizuj", "-k", cfg)
                stan = cfg.parent / "stan-lab.json"
                przed = stan.read_bytes()
                self.assertEqual(json.loads(przed)["serwer"], self.adres)
                cfg.write_text(cfg.read_text().replace("127.0.0.1", "localhost"))
                self.http.zadania.clear()
                self.sprawdz_kod(jezyk, 2, "uruchom", "--raz", "-k", cfg)
                self.sprawdz_kod(jezyk, 2, "inicjalizuj", "--wymus", "-k", cfg)
                self.assertEqual(self.http.zadania, [])
                self.assertEqual(stan.read_bytes(), przed)

    def test_warunkowy_get_i_bledy_bez_zmiany_stanu(self):
        for jezyk in PROGRAMY:
            cfg = self.konfiguracja(jezyk)
            stan = cfg.parent / "stan-lab.json"
            args = ["uruchom", "--raz", "-k", cfg]
            self.resetuj()
            self.http.typ = "text/html"
            self.sprawdz_kod(jezyk, 1, "inicjalizuj", "-k", cfg)
            self.assertFalse(stan.exists())
            self.resetuj()
            self.http.stara_data = True
            self.sprawdz_kod(jezyk, 1, "inicjalizuj", "-k", cfg)
            self.assertFalse(stan.exists())
            self.resetuj()
            self.http.gzip = True
            self.sprawdz_kod(jezyk, 0, "inicjalizuj", "-k", cfg)
            przed = stan.read_bytes()
            for kod in (304, 200, 429, 503):
                with self.subTest(jezyk=jezyk, kod=kod):
                    self.http.status = kod
                    self.sprawdz_kod(jezyk, 0 if kod in (200, 304) else 1, *args)
                    self.assertEqual(self.http.zadania[-1], (self.feed, '"kopia"'))
                    self.assertEqual(stan.read_bytes(), przed)
            self.resetuj()
            self.http.stara_data = True
            self.sprawdz_kod(jezyk, 1, *args)
            self.assertEqual(stan.read_bytes(), przed)
            self.resetuj()
            self.http.dane[self.feed]["sequence"] += 1
            self.assertIn("podpis_niepoprawny", self.sprawdz_kod(jezyk, 1, *args))
            self.assertEqual(stan.read_bytes(), przed)
            self.sprawdz_kod(jezyk, 1, "inicjalizuj", "--wymus", "-k", cfg)
            self.assertEqual(stan.read_bytes(), przed)


if __name__ == "__main__":
    unittest.main()
