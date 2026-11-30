"""Ochrona ostatniego stanu C przy równoległej lub nieudanej inicjalizacji."""
import fcntl
import json
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import subprocess
import tempfile
import threading
import unittest


KATALOG = Path(__file__).resolve().parents[1]


class NiedostepnyFeed(BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.zadania.append(self.path)
        self.send_response(503)
        self.end_headers()

    def log_message(self, format, *args):
        pass


class TestInicjalizacjaC(unittest.TestCase):
    def test_blad_http_i_blokada_chronia_poprzedni_stan(self):
        with tempfile.TemporaryDirectory() as tmp, HTTPServer(("127.0.0.1", 0), NiedostepnyFeed) as http:
            http.zadania = []
            watek = threading.Thread(target=http.serve_forever, daemon=True)
            watek.start()
            try:
                katalog = Path(tmp)
                cfg = json.loads((KATALOG / "konfiguracja.przyklad.json").read_text())
                cfg.update(serwer=f"http://127.0.0.1:{http.server_port}", dopusc_http_lokalny=True,
                           plik_stanu="stan.json", wyjscie={"typ": "symulacja"})
                cfg["klucze"][0]["plik_pem"] = str(KATALOG / cfg["klucze"][0]["plik_pem"])
                konf = katalog / "konfiguracja.json"
                konf.write_text(json.dumps(cfg))
                stan = katalog / "stan.json"
                tresc = json.dumps(dict(wersja_stanu=1, ostatnia_sekwencja=12,
                                       komendy={}, oczekujace={}, obserwacje={})).encode()
                stan.write_bytes(tresc)
                polecenie = [str(KATALOG / "odbiornik-iot-feed"), "inicjalizuj",
                             "-k", str(konf), "--wymus"]
                with (katalog / "stan.json.lock").open("w") as blokada:
                    fcntl.flock(blokada.fileno(), fcntl.LOCK_EX)
                    zajety = subprocess.run(polecenie, capture_output=True, timeout=5)
                self.assertEqual(zajety.returncode, 2, zajety.stderr)
                self.assertEqual(http.zadania, [])
                self.assertEqual(stan.read_bytes(), tresc)
                brak_kopii = subprocess.run(polecenie, capture_output=True, timeout=5)
                self.assertEqual(brak_kopii.returncode, 1, brak_kopii.stderr)
                self.assertEqual(http.zadania, ["/api/v1/iot/feed"])
                self.assertEqual(stan.read_bytes(), tresc)
                self.assertEqual(list(katalog.glob("stan.json.bak-*")), [])
            finally:
                http.shutdown()
                watek.join()


if __name__ == "__main__":
    unittest.main()
