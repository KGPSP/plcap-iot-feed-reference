#!/usr/bin/env python3
"""
Stanowisko testowe: lokalny serwer IoT Feed podpisany kluczem LABORATORYJNYM.

Służy do prób odbiornika (IOT-02...IOT-11) bez publikowania alarmów w systemie
(instrukcja krajowa odbiornika IoT Feed, rozdz. 10). Serwer odtwarza kontrakt
PL-CAP-DIST-IOT: te same ścieżki, pola, kanoniczny JSON, podpis Ed25519, ETag/304,
generatedAt w kubełkach 5 s, sequence rosnące, feedExpiresAt = generatedAt + 60 s.

Środowisko feedu to "demo". Klucza laboratoryjnego NIGDY nie wpisuje się do
konfiguracji produkcyjnej (IOT-CONF-040).

Przykład:
  python3 stanowisko_testowe.py --katalog lab --terc 2061011 --scenariusz start
  python3 odbiornik_iot_feed.py inicjalizuj -k lab/konfiguracja-lab.json
  python3 odbiornik_iot_feed.py uruchom -k lab/konfiguracja-lab.json
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import sys
import threading
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Iterable, List, Optional

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.serialization import (
    Encoding,
    NoEncryption,
    PrivateFormat,
    PublicFormat,
    load_pem_private_key,
)

sys.path.insert(0, str(Path(__file__).resolve().parent))
from odbiornik_iot_feed import PROFIL, ZAKRES_PODPISU, iso, kanoniczny_json, odcisk_klucza  # noqa: E402

KUBELEK_S = 5
WAZNOSC_FEEDU_S = 60
OKNO_STARTU_S = 180
SCENARIUSZE = ("pusty", "start", "anulowanie", "odwolanie", "obcy-teren", "simc", "cwiczenie", "powiat-dla-gminy")


# ---------------------------------------------------------------------------
# Budowa i podpis feedu (używane także przez testy)
# ---------------------------------------------------------------------------

def zbuduj_komende(cid: str, *, nie_wczesniej: datetime, nie_pozniej: datetime, typ: str = "START",
                   sygnal: Optional[str] = None, terc: str = "2061011",
                   nazwa_geokodu: str = "PL-TERYT:TERC-GMI", cap_status: str = "Actual",
                   stan: str = "Published", klasa: str = "SIREN_CONTROLLER",
                   zastepuje: Iterable[str] = (), sekwencja: int = 0,
                   opis_obszaru: str = "obszar testowy") -> dict:
    if sygnal is None:
        sygnal = {"START": "SIREN_ALARM_MODULATED_3M", "CANCEL_PENDING": "SIREN_CANCEL_PENDING",
                  "ALL_CLEAR": "SIREN_ALL_CLEAR_CONTINUOUS_3M"}.get(typ, "")
    identyfikator = cid.replace("iot-start-", "").replace("iot-cancel-", "")
    return {
        "iotCommandId": cid,
        "commandType": typ,
        "targetDeviceClass": klasa,
        "signalCode": sygnal,
        "capIdentifier": identyfikator,
        "capMsgType": "Alert" if typ == "START" else "Cancel",
        "capStatus": cap_status,
        "capReferences": None,
        "state": stan,
        "commandSequence": sekwencja,
        "replacesCommandIds": list(zastepuje),
        "area": {"areaDesc": opis_obszaru, "geocodes": [{"valueName": nazwa_geokodu, "value": terc}]},
        "actionNotBefore": iso(nie_wczesniej),
        "actionNotAfter": iso(nie_pozniej),
        "createdAt": iso(nie_wczesniej),
    }


def kubelek(chwila: datetime) -> datetime:
    sekundy = int(chwila.timestamp()) // KUBELEK_S * KUBELEK_S
    return datetime.fromtimestamp(sekundy, tz=timezone.utc)


def zbuduj_feed(*, teraz: datetime, komendy: Iterable[dict] = (), srodowisko: str = "demo",
                sekwencja: Optional[int] = None, wersja_profilu: str = "0.1",
                wersja_slownika: str = "2026.1", waznosc_s: int = WAZNOSC_FEEDU_S) -> dict:
    wygenerowano = kubelek(teraz)
    komendy = list(komendy)
    sekwencja = int(wygenerowano.timestamp() * 1000) if sekwencja is None else sekwencja
    for komenda in komendy:
        komenda["commandSequence"] = sekwencja  # jak na serwerze: sekwencja feedu
    return {
        "profile": PROFIL,
        "profileVersion": wersja_profilu,
        "environment": srodowisko,
        "dictionaryVersion": wersja_slownika,
        "generatedAt": iso(wygenerowano),
        "sequence": sekwencja,
        "feedExpiresAt": iso(wygenerowano + timedelta(seconds=waznosc_s)),
        "activeCommands": komendy,
        "eventWindow": [
            {
                "capIdentifier": k["capIdentifier"],
                "capMsgType": k["capMsgType"],
                "capStatus": k["capStatus"],
                "capReferences": k["capReferences"],
                "state": k["state"],
                "sentAt": k["createdAt"],
                "expiresAt": iso(wygenerowano + timedelta(hours=1)),
                "commandIds": [k["iotCommandId"]],
            }
            for k in komendy if k["commandType"] != "ALL_CLEAR"
        ],
    }


def podpisz(feed_bez_podpisu: dict, klucz: Ed25519PrivateKey, kid: str) -> dict:
    podpis = klucz.sign(kanoniczny_json(feed_bez_podpisu))
    wynik = dict(feed_bez_podpisu)
    wynik["signature"] = {
        "alg": "Ed25519",
        "kid": kid,
        "signedFields": list(ZAKRES_PODPISU),
        "value": base64.urlsafe_b64encode(podpis).rstrip(b"=").decode("ascii"),
    }
    return wynik


def pem_publiczny(klucz: Ed25519PrivateKey) -> str:
    return klucz.public_key().public_bytes(Encoding.PEM, PublicFormat.SubjectPublicKeyInfo).decode("ascii")


# ---------------------------------------------------------------------------
# Scenariusze
# ---------------------------------------------------------------------------

class Scenariusz:
    """Komendy w funkcji czasu, liczone od startu serwera t0."""

    def __init__(self, nazwa: str, terc: str, t0: datetime, opoznienie_s: float = 0.0,
                 anuluj_po_s: float = 20.0):
        if nazwa not in SCENARIUSZE:
            raise ValueError(f"nieznany scenariusz {nazwa}")
        if not 0 < anuluj_po_s < 60:
            raise ValueError("anuluj_po_s musi być w przedziale (0, 60) - przed oknem startu")
        self.nazwa, self.terc, self.t0 = nazwa, terc, t0
        self.publikacja = t0 + timedelta(seconds=opoznienie_s)
        self.anuluj_po = timedelta(seconds=anuluj_po_s)
        self.znacznik = t0.strftime("%Y%m%dT%H%M%S")

    def komendy(self, teraz: datetime) -> List[dict]:
        """Komenda pojawia się w chwili publikacji (t0 + opóźnienie), jak na serwerze."""
        cid = f"iot-start-PL-CAP-LAB-{self.znacznik}-{self.nazwa.upper()}"
        if self.nazwa == "pusty" or teraz < self.publikacja:
            return []
        if self.nazwa == "odwolanie":
            koniec = self.publikacja + timedelta(seconds=300)
            if teraz > koniec:
                return []
            decyzja = zbuduj_komende(cid.replace("iot-start-", "iot-allclear-"), typ="ALL_CLEAR",
                                     nie_wczesniej=self.publikacja, nie_pozniej=koniec, terc=self.terc)
            decyzja["announcedCommandId"] = cid
            return [decyzja]
        if self.nazwa == "anulowanie":
            # START z oknem 60 s po publikacji (oczekuje), a po anuluj_po_s CANCEL_PENDING.
            poczatek = self.publikacja + timedelta(seconds=60)
            koniec = poczatek + timedelta(seconds=OKNO_STARTU_S)
            moment = self.publikacja + self.anuluj_po
            if teraz < moment:
                return [zbuduj_komende(cid, nie_wczesniej=poczatek, nie_pozniej=koniec, terc=self.terc)]
            return [zbuduj_komende(cid.replace("iot-start-", "iot-cancel-"), typ="CANCEL_PENDING",
                                   nie_wczesniej=moment, nie_pozniej=moment + timedelta(hours=1),
                                   terc=self.terc, zastepuje=[cid])]
        poczatek = self.publikacja
        koniec = poczatek + timedelta(seconds=OKNO_STARTU_S)
        if teraz > koniec:
            return []  # jak serwer: po actionNotAfter komenda znika z feedu
        warianty = {
            "start": {},
            "obcy-teren": {"terc": "1465011"},
            "simc": {"nazwa_geokodu": "PL-TERYT:SIMC"},
            "cwiczenie": {"cap_status": "Exercise"},
            "powiat-dla-gminy": {},
        }
        parametry = {"terc": self.terc, **warianty[self.nazwa]}
        komenda = zbuduj_komende(cid, nie_wczesniej=poczatek, nie_pozniej=koniec, **parametry)
        if self.nazwa == "powiat-dla-gminy":
            # Alert dla jednej gminy wobec urządzenia skonfigurowanego kodem powiatu - nie kwalifikuje.
            komenda["area"]["geocodes"] = [{"valueName": "PL-TERYT:TERC-GMI", "value": self.terc[:4] + "011"}]
        return [komenda]


# ---------------------------------------------------------------------------
# Serwer HTTP
# ---------------------------------------------------------------------------

class StanowiskoTestowe:
    def __init__(self, klucz: Ed25519PrivateKey, kid: str, scenariusz: Scenariusz,
                 kod_bledu: Optional[int] = None, liczba_bledow: int = 0):
        self.klucz, self.kid, self.scenariusz = klucz, kid, scenariusz
        self.kod_bledu, self.pozostale_bledy = kod_bledu, liczba_bledow
        self.blokada = threading.Lock()
        self.zadania: List[str] = []

    def feed(self, teraz: datetime, profil: str = "0.1") -> bytes:
        # W jednej sekwencji producent wydaje identyczne bajty. W pierwszym
        # przedziale scenariusz istnieje dopiero od chwili uruchomienia serwera.
        chwila = max(kubelek(teraz), self.scenariusz.t0)
        komendy = self.scenariusz.komendy(chwila)
        if profil == "0.1":
            komendy = [k for k in komendy if k["commandType"] != "ALL_CLEAR"]
        feed = zbuduj_feed(teraz=teraz, komendy=komendy, wersja_profilu=profil,
                           wersja_slownika="2026.2" if profil == "0.2" else "2026.1")
        return json.dumps(podpisz(feed, self.klucz, self.kid), ensure_ascii=False).encode("utf-8")

    def zasob(self, sciezka: str, teraz: datetime) -> Optional[bytes]:
        for profil, baza, slownik in (("0.1", "/api/v1/iot", "2026.1"),
                                     ("0.2", "/api/v1/iot/0.2", "2026.2")):
            sygnaly = ["SIREN_ALARM_MODULATED_3M", "SIREN_CANCEL_PENDING"]
            if profil == "0.2":
                sygnaly.append("SIREN_ALL_CLEAR_CONTINUOUS_3M")
            if sciezka == baza + "/feed":
                return self.feed(teraz, profil)
            if sciezka == baza + "/profile":
                return json.dumps({"profile": PROFIL, "profileVersion": profil, "direction": "one-way",
                                   "readOnly": True, "deviceClasses": ["SIREN_CONTROLLER"],
                                   "signalCodes": sygnaly, "executionProof": "not-provided-by-feed"}).encode()
            if sciezka == baza + "/dictionaries":
                return json.dumps({"dictionaryVersion": slownik, "deviceClasses": ["SIREN_CONTROLLER"],
                                   "signalCodes": sygnaly}).encode()
        if sciezka == "/api/v1/iot/public-key":
            pem = pem_publiczny(self.klucz)
            return json.dumps({"environment": "demo", "alg": "Ed25519", "previous": [], "current": {
                "kid": self.kid, "publicKeyPem": pem, "activatedAt": iso(self.scenariusz.t0)[:10],
                "fingerprintSha256": odcisk_klucza(self.klucz.public_key())}}).encode()
        return None

    def obsluga(self):
        stanowisko = self

        class Obsluga(BaseHTTPRequestHandler):
            def log_message(self, fmt, *args):  # cisza w testach; zapis w liście żądań
                return

            def _wyslij(self, kod: int, cialo: bytes = b"", naglowki: Optional[dict] = None,
                        typ: str = "application/json; charset=utf-8"):
                self.send_response(kod)  # dodaje nagłówek Date
                if cialo or kod != 304:
                    self.send_header("Content-Type", typ)
                for nazwa, wartosc in (naglowki or {}).items():
                    self.send_header(nazwa, wartosc)
                self.send_header("Content-Length", str(len(cialo)))
                self.end_headers()
                self.wfile.write(cialo)

            def do_GET(self):
                with stanowisko.blokada:
                    stanowisko.zadania.append(self.path)
                    if stanowisko.kod_bledu and stanowisko.pozostale_bledy > 0:
                        stanowisko.pozostale_bledy -= 1
                        naglowki = {"Retry-After": "2"} if stanowisko.kod_bledu in (429, 503) else {}
                        problem = json.dumps({"status": stanowisko.kod_bledu}).encode()
                        return self._wyslij(stanowisko.kod_bledu, problem, naglowki, "application/problem+json")
                if "application/json" not in self.headers.get("Accept", ""):
                    return self._wyslij(406, b'{"status":406}', typ="application/problem+json")
                cialo = stanowisko.zasob(self.path.split("?")[0], datetime.now(timezone.utc))
                if cialo is None:
                    return self._wyslij(404, b'{"status":404}', typ="application/problem+json")
                etag = '"' + hashlib.sha256(cialo).hexdigest() + '"'
                naglowki = {"ETag": etag, "Cache-Control": "public, max-age=5, must-revalidate"}
                if self.headers.get("If-None-Match") == etag:
                    return self._wyslij(304, b"", naglowki)
                return self._wyslij(200, cialo, naglowki)

        return Obsluga

    def serwer(self, host: str = "127.0.0.1", port: int = 0) -> ThreadingHTTPServer:
        return ThreadingHTTPServer((host, port), self.obsluga())


def klucz_laboratoryjny(katalog: Path) -> Ed25519PrivateKey:
    plik = katalog / "klucz-lab.prywatny.pem"
    if plik.exists():
        return load_pem_private_key(plik.read_bytes(), password=None)
    klucz = Ed25519PrivateKey.generate()
    katalog.mkdir(parents=True, exist_ok=True)
    plik.write_bytes(klucz.private_bytes(Encoding.PEM, PrivateFormat.PKCS8, NoEncryption()))
    os.chmod(plik, 0o600)
    return klucz


def zapisz_konfiguracje_odbiornika(katalog: Path, klucz: Ed25519PrivateKey, kid: str, port: int,
                                   terc: str, tryb: str, profil: str = "0.1") -> Path:
    (katalog / "klucz-lab.pem").write_text(pem_publiczny(klucz), encoding="ascii")
    konfiguracja = {
        "_uwaga": "WYŁĄCZNIE stanowisko testowe. Klucz i środowisko 'demo' nie trafiają do produkcji.",
        "serwer": f"http://127.0.0.1:{port}",
        "dopusc_http_lokalny": True,
        "srodowisko": "demo",
        "profil_iot": profil,
        "klasa_urzadzenia": "SIREN_CONTROLLER",
        "terc": [terc],
        "klucze": [{"kid": kid, "plik_pem": "klucz-lab.pem", "odcisk_sha256": odcisk_klucza(klucz.public_key())}],
        "plik_stanu": "stan-lab.json",
        "tryb": tryb,
        "okres_s": 10,
        "timeout_s": 5,
        "wyjscie": {"typ": "symulacja"},
    }
    plik = katalog / "konfiguracja-lab.json"
    plik.write_text(json.dumps(konfiguracja, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    return plik


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Lokalny serwer IoT Feed do prób odbiornika.")
    parser.add_argument("--katalog", type=Path, default=Path("lab"))
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--terc", default="2061011", help="TERC urządzenia z karty konfiguracji")
    parser.add_argument("--scenariusz", choices=SCENARIUSZE, default="start")
    parser.add_argument("--opoznienie-s", type=float, default=30.0, help="start okna komendy po uruchomieniu")
    parser.add_argument("--anuluj-po-s", type=float, default=20.0)
    parser.add_argument("--tryb-odbiornika", choices=("obserwacja", "wykonanie"), default="obserwacja")
    parser.add_argument("--kod-bledu", type=int, choices=(406, 429, 500, 503))
    parser.add_argument("--liczba-bledow", type=int, default=0, help="ile pierwszych żądań kończy się błędem")
    args = parser.parse_args(argv)

    klucz = klucz_laboratoryjny(args.katalog)
    t0 = datetime.now(timezone.utc)
    kid = "lab-" + odcisk_klucza(klucz.public_key())[:8]
    stanowisko = StanowiskoTestowe(klucz, kid, Scenariusz(args.scenariusz, args.terc, t0, args.opoznienie_s,
                                                          args.anuluj_po_s), args.kod_bledu, args.liczba_bledow)
    serwer = stanowisko.serwer(port=args.port)
    plik = zapisz_konfiguracje_odbiornika(args.katalog, klucz, kid, serwer.server_address[1], args.terc,
                                          args.tryb_odbiornika, "0.2" if args.scenariusz == "odwolanie" else "0.1")
    print(f"Stanowisko testowe: http://127.0.0.1:{serwer.server_address[1]}  scenariusz={args.scenariusz}  "
          f"TERC={args.terc}  kid={kid}", flush=True)
    print(f"Konfiguracja odbiornika: {plik}", flush=True)
    print(f"  python3 odbiornik_iot_feed.py inicjalizuj -k {plik}   (przed startem scenariusza)", flush=True)
    print(f"  python3 odbiornik_iot_feed.py uruchom -k {plik}", flush=True)
    try:
        serwer.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
