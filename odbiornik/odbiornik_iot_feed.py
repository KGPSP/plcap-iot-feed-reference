#!/usr/bin/env python3
"""
Odbiornik publicznego IoT Feed PL-CAP - implementacja referencyjna dla wariantu A.

Wariant A (wzór porozumienia KG PSP v1.2, § 3 ust. 2): sterownik syreny pracuje
jako odbiornik publicznego IoT Feed. Sam łączy się z serwerem przez HTTPS,
pobiera podpisaną listę komend, sprawdza podpis Ed25519 zatwierdzonym kluczem
publicznym Operatora i wykonuje wyłącznie komendy dla swojego obszaru (TERC).
Do serwera niczego nie wysyła - profil PL-CAP-DIST-IOT jest jednokierunkowy.

Polecenia:
  klucz        pobiera zestaw kluczy publicznych do potwierdzenia poza pasmem
  sprawdz      jednorazowa diagnostyka serwera, klucza i feedu (niczego nie zmienia)
  inicjalizuj  pierwsze utworzenie trwałego stanu (wykonuje uprawniona obsługa)
  uruchom      praca ciągła w trybie z konfiguracji: obserwacja albo wykonanie

Wymagania: Python 3.9+, pakiet cryptography (requirements.txt), Linux albo macOS.
Instrukcja: ../README.md
"""
from __future__ import annotations

import argparse
import base64
import email.utils
import fcntl
import hashlib
import json
import logging
import os
import random
import re
import signal
import shutil
import ssl
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
import zlib
from collections import deque
from dataclasses import dataclass, field, replace
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
from cryptography.hazmat.primitives.serialization import (
    Encoding,
    PublicFormat,
    load_pem_public_key,
)

# Przewodnik integracji i źródła danych są w ../INTEGRACJA.md i ../ZRODLA.md.
# Metadane Operatora podają wspierany kontrakt dla dystrybucji poleceń PL-CAP-DIST-IOT.
WERSJA = "1.2.0"
PROFIL = "PL-CAP-DIST-IOT"
ZAKRES_PODPISU = ["feed-without-signature"]
START = "START"
CANCEL_PENDING = "CANCEL_PENDING"
ALL_CLEAR = "ALL_CLEAR"
SYGNAL_ODWOLANIA = "SIREN_ALL_CLEAR_CONTINUOUS_3M"
SLOWNIKI = {"0.1": "2026.1", "0.2": "2026.2"}
LIMIT_ID = 50_000
LIMIT_BAJTOW_ID = 4 * 1024 * 1024
# Pary typu i kodu sygnału z profilu 0.1 i słownika 2026.1 (GET /api/v1/iot/dictionaries).
PARY_KOMEND = {
    (START, "SIREN_ALARM_MODULATED_3M"),
    (CANCEL_PENDING, "SIREN_CANCEL_PENDING"),
}
CZAS_SYGNALU_S = 180.0  # alarm modulowany 3 min (załącznik do rozporządzenia, Dz.U. 2025 poz. 645)
RETENCJA = timedelta(hours=24)  # IOT-CONF-024
MAKS_ODPOWIEDZ = 2 * 1024 * 1024
ODSTEPY_AWARYJNE_S = (30.0, 60.0, 120.0)
USER_AGENT = f"odbiornik-iot-feed-wariant-a/{WERSJA}"

SCIEZKA_FEED = "/api/v1/iot/feed"
SCIEZKA_PROFIL = "/api/v1/iot/profile"
SCIEZKA_SLOWNIKI = "/api/v1/iot/dictionaries"
SCIEZKA_KLUCZ = "/api/v1/iot/public-key"

WYMAGANE_POLA_FEEDU = (
    "profile", "profileVersion", "environment", "dictionaryVersion", "generatedAt",
    "sequence", "feedExpiresAt", "activeCommands", "eventWindow", "signature",
)
WYMAGANE_POLA_KOMENDY = (
    "iotCommandId", "commandType", "targetDeviceClass", "signalCode", "capIdentifier",
    "capMsgType", "capStatus", "capReferences", "state", "commandSequence",
    "replacesCommandIds", "area", "actionNotBefore", "actionNotAfter", "createdAt",
)

log = logging.getLogger("odbiornik")


# ---------------------------------------------------------------------------
# 1. Reguła zawierania TERC (ADR-0070, IOT-CONF-035..039)
# ---------------------------------------------------------------------------

# [0-9] zamiast \d: w Pythonie \d dopuszcza cyfry spoza ASCII (np. "２０").
_TERC = re.compile(r"[0-9]{2}(?:[0-9]{2}(?:[0-9]{3})?)?")
NAZWY_GEOKODOW_TERC = frozenset(
    {"TERYT", "PL-TERYT:TERC-WOJ", "PL-TERYT:TERC-POW", "PL-TERYT:TERC-GMI"}
)


def _kod(kod: Any) -> Optional[str]:
    """Kod w postaci kanonicznej (2, 4 albo 7 cyfr albo "PL") albo None (fail-closed)."""
    if not isinstance(kod, str):
        return None
    wartosc = kod.strip()
    if wartosc.upper() == "PL":
        return "PL"
    return wartosc if _TERC.fullmatch(wartosc) else None


def obszar_obejmuje(kod_alertu: Any, kod_urzadzenia: Any) -> bool:
    """Czy obszar alertu obejmuje CAŁY teren urządzenia (równy albo nadrzędny)."""
    alert = _kod(kod_alertu)
    urzadzenie = _kod(kod_urzadzenia)
    if alert is None or urzadzenie is None:
        return False
    if alert == "PL":
        return True
    if urzadzenie == "PL":
        return False
    if alert == urzadzenie:
        return True
    if len(alert) == 7:
        # Gmina jest nadrzędna wyłącznie wobec własnych części: gmina
        # miejsko-wiejska (rodzaj 3) obejmuje miasto (4) i obszar wiejski (5).
        return (
            len(urzadzenie) == 7
            and alert[:6] == urzadzenie[:6]
            and alert[6] == "3"
            and urzadzenie[6] in ("4", "5")
        )
    return urzadzenie.startswith(alert)  # województwo (2) i powiat (4): prefiks


def geokod_obejmuje(geokod: Any, kod_urzadzenia: str) -> bool:
    if not isinstance(geokod, dict) or not isinstance(geokod.get("valueName"), str):
        return False
    if geokod["valueName"] not in NAZWY_GEOKODOW_TERC:
        return False  # PL-TERYT:SIMC, PL-TERYT:ULIC i inne rejestry są pomijane
    return obszar_obejmuje(geokod.get("value"), kod_urzadzenia)


def komenda_obejmuje(komenda: dict, kody_urzadzenia: List[str]) -> bool:
    """Wystarczy jeden geokod komendy obejmujący jeden z kodów urządzenia."""
    obszar = komenda.get("area")
    geokody = obszar.get("geocodes") if isinstance(obszar, dict) else None
    if not isinstance(geokody, list):
        return False
    return any(geokod_obejmuje(g, k) for g in geokody for k in kody_urzadzenia)


# ---------------------------------------------------------------------------
# 2. Kanoniczny JSON i podpis Ed25519 (IOT-CONF-013..015)
# ---------------------------------------------------------------------------

def _odrzuc_stala(nazwa: str) -> Any:
    raise ValueError(f"niedozwolona wartość JSON: {nazwa}")


def _unikalne_pola(pary: list) -> dict:
    wynik = dict(pary)
    if len(wynik) != len(pary):
        raise ValueError("powtórzona nazwa pola JSON")
    return wynik


def wczytaj_json(dane: bytes) -> Any:
    return json.loads(dane.decode("utf-8"), parse_constant=_odrzuc_stala,
                      object_pairs_hook=_unikalne_pola)


def kanoniczny_json(wartosc: Any) -> bytes:
    """Klucze każdego obiektu posortowane, bez białych znaków, tablice w kolejności, UTF-8.

    Odpowiada canonicalizeJson z CAP_ALERT (JSON.stringify z sortowaniem kluczy).
    Zgodność potwierdza wzorzec golden vector i próbka z serwera (testy).
    """
    return json.dumps(
        wartosc, ensure_ascii=False, sort_keys=True, separators=(",", ":"), allow_nan=False
    ).encode("utf-8")


_BASE64URL = re.compile(r"[A-Za-z0-9_-]+={0,2}")


def _base64url(tekst: Any) -> bytes:
    if not isinstance(tekst, str) or not _BASE64URL.fullmatch(tekst):
        raise ValueError("podpis nie jest base64url")
    rdzen = tekst.rstrip("=")
    return base64.urlsafe_b64decode(rdzen + "=" * (-len(rdzen) % 4))


def sprawdz_podpis(feed: dict, klucze: Dict[str, Ed25519PublicKey]) -> Tuple[bool, str]:
    # Mapa kluczy pochodzi z konfiguracji urządzenia. Kid z feedu wybiera istniejący wpis.
    # Podpis obejmuje także eventWindow. Regułę serializacji sprawdzają podpisane wektory.
    """Weryfikuje podpis feedu. Zwraca (wynik, przyczyna)."""
    podpis = feed.get("signature")
    if not isinstance(podpis, dict):
        return False, "brak_podpisu"
    if podpis.get("alg") != "Ed25519":
        return False, "niedozwolony_algorytm"
    if podpis.get("signedFields") != ZAKRES_PODPISU:
        return False, "niedozwolony_zakres_podpisu"
    kid = podpis.get("kid")
    klucz = klucze.get(kid) if isinstance(kid, str) else None
    if klucz is None:
        return False, f"nieznany_kid:{kid}"
    try:
        wartosc = _base64url(podpis.get("value"))
        if len(wartosc) != 64:
            return False, "zly_format_podpisu"
        tresc = kanoniczny_json({k: v for k, v in feed.items() if k != "signature"})
        klucz.verify(wartosc, tresc)
    except InvalidSignature:
        return False, "podpis_niepoprawny"
    except (ValueError, TypeError, UnicodeError):
        return False, "zly_format_podpisu"
    return True, "ok"


def odcisk_klucza(klucz: Ed25519PublicKey) -> str:
    """SHA-256 nad bajtami SPKI DER (hex) - tak liczy go serwer (fingerprintSha256)."""
    der = klucz.public_bytes(Encoding.DER, PublicFormat.SubjectPublicKeyInfo)
    return hashlib.sha256(der).hexdigest()


def wczytaj_klucz_pem(pem: bytes) -> Ed25519PublicKey:
    klucz = load_pem_public_key(pem)
    if not isinstance(klucz, Ed25519PublicKey):
        raise ValueError("klucz nie jest kluczem publicznym Ed25519")
    return klucz


# ---------------------------------------------------------------------------
# 3. Czas
# ---------------------------------------------------------------------------

_ISO = re.compile(
    r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.([0-9]{1,6}))?(?:Z|[+-][0-9]{2}:[0-9]{2})"
)


def czas_iso(wartosc: Any) -> datetime:
    """Znacznik czasu ze strefą (np. 2026-11-17T15:30:10.000Z) -> datetime UTC."""
    if not isinstance(wartosc, str):
        raise ValueError("czas nie jest tekstem")
    dopasowanie = _ISO.fullmatch(wartosc)
    if not dopasowanie:
        raise ValueError(f"niepoprawny znacznik czasu: {wartosc!r}")
    tekst = wartosc[:-1] + "+00:00" if wartosc.endswith("Z") else wartosc
    ulamek = dopasowanie.group(1)
    if ulamek:  # Python < 3.11 przyjmuje wyłącznie 3 albo 6 cyfr ułamka
        tekst = tekst.replace("." + ulamek, "." + ulamek.ljust(6, "0"), 1)
    return datetime.fromisoformat(tekst).astimezone(timezone.utc)


def iso(chwila: datetime) -> str:
    return chwila.astimezone(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def teraz_utc() -> datetime:
    return datetime.now(timezone.utc)


# ---------------------------------------------------------------------------
# 4. Konfiguracja
# ---------------------------------------------------------------------------

class BladKonfiguracji(Exception):
    pass


@dataclass
class ZaufanyKlucz:
    kid: str
    klucz: Ed25519PublicKey
    odcisk: str
    wazny_do: Optional[datetime] = None


@dataclass
class Konfiguracja:
    serwer: str
    srodowisko: str
    wersje_profilu: List[str]
    wersje_slownika: List[str]
    klasa_urzadzenia: str
    terc: List[str]
    klucze: List[ZaufanyKlucz]
    plik_stanu: Path
    tryb: str = "obserwacja"
    okres_s: float = 30.0
    timeout_s: float = 10.0
    max_rozjazd_zegara_s: float = 30.0
    wyjscie: Dict[str, Any] = field(default_factory=lambda: {"typ": "symulacja"})
    dopusc_http_lokalny: bool = False

    profil_iot: str = "0.1"

    @property
    def strumien(self) -> str:
        return "|".join((self.srodowisko, self.profil_iot, SLOWNIKI[self.profil_iot]))

    def adres(self, sciezka: str) -> str:
        if self.profil_iot == "0.2" and sciezka in (SCIEZKA_FEED, SCIEZKA_PROFIL, SCIEZKA_SLOWNIKI):
            sciezka = sciezka.replace("/iot/", "/iot/0.2/")
        return self.serwer + sciezka

    def aktywne_klucze(self, teraz: datetime) -> Dict[str, Ed25519PublicKey]:
        return {k.kid: k.klucz for k in self.klucze if k.wazny_do is None or teraz < k.wazny_do}


_ZNANE_POLA = {
    "serwer", "srodowisko", "wersje_profilu", "wersje_slownika", "klasa_urzadzenia",
    "terc", "klucze", "plik_stanu", "tryb", "okres_s", "profil_iot", "timeout_s",
    "max_rozjazd_zegara_s", "wyjscie", "dopusc_http_lokalny",
}
_HOSTY_LOKALNE = {"127.0.0.1", "localhost", "::1"}


def sprawdz_adres_serwera(serwer: str, dopusc_http_lokalny: bool) -> str:
    serwer = serwer.strip().rstrip("/")
    czesci = urllib.parse.urlsplit(serwer)
    if czesci.path or czesci.query or czesci.fragment or not czesci.hostname or czesci.username is not None:
        raise BladKonfiguracji("serwer: podaj sam adres, np. https://alarm.gov.pl")
    if czesci.scheme == "https":
        return serwer
    if czesci.scheme == "http" and dopusc_http_lokalny and czesci.hostname in _HOSTY_LOKALNE:
        log.warning("Połączenie HTTP bez TLS z %s - dopuszczalne wyłącznie na stanowisku testowym", serwer)
        return serwer
    raise BladKonfiguracji("serwer musi być adresem https:// (HTTP tylko lokalnie, na stanowisku testowym)")


def _lista_tekstow(dane: dict, nazwa: str) -> List[str]:
    wartosc = dane.get(nazwa)
    if not isinstance(wartosc, list) or not wartosc or not all(isinstance(x, str) and x for x in wartosc):
        raise BladKonfiguracji(f"{nazwa}: wymagana niepusta lista tekstów")
    return list(wartosc)


def _liczba(dane: dict, nazwa: str, domyslna: float, od: float, do: float) -> float:
    wartosc = dane.get(nazwa, domyslna)
    if isinstance(wartosc, bool) or not isinstance(wartosc, (int, float)) or not od <= wartosc <= do:
        raise BladKonfiguracji(f"{nazwa}: wymagana liczba z zakresu {od}-{do}")
    return float(wartosc)


def _data_waznosci(wartosc: Any) -> Optional[datetime]:
    if wartosc is None:
        return None
    try:
        if isinstance(wartosc, str) and re.fullmatch(r"[0-9]{4}-[0-9]{2}-[0-9]{2}", wartosc):
            return datetime.strptime(wartosc, "%Y-%m-%d").replace(tzinfo=timezone.utc)
        return czas_iso(wartosc)
    except ValueError:
        raise BladKonfiguracji(f"wazny_do: niepoprawna data {wartosc!r}") from None


def _wczytaj_klucze(lista: Any, katalog: Path) -> List[ZaufanyKlucz]:
    # Instalator potwierdza odcisk SPKI DER osobnym kanałem przed wpisaniem go do konfiguracji.
    if not isinstance(lista, list) or not lista:
        raise BladKonfiguracji("klucze: wymagany co najmniej jeden zatwierdzony klucz publiczny")
    wynik = []
    for pozycja in lista:
        if not isinstance(pozycja, dict):
            raise BladKonfiguracji("klucze: każda pozycja musi być obiektem")
        kid = pozycja.get("kid")
        odcisk = str(pozycja.get("odcisk_sha256", "")).strip().lower()
        if not isinstance(kid, str) or not kid:
            raise BladKonfiguracji("klucze: brak kid")
        if not re.fullmatch(r"[0-9a-f]{64}", odcisk):
            raise BladKonfiguracji(f"klucz {kid}: odcisk_sha256 musi mieć 64 znaki szesnastkowe")
        if "plik_pem" in pozycja:
            sciezka = (katalog / str(pozycja["plik_pem"])).resolve()
            try:
                pem = sciezka.read_bytes()
            except OSError as blad:
                raise BladKonfiguracji(f"klucz {kid}: nie można odczytać {sciezka}: {blad}") from None
        elif isinstance(pozycja.get("pem"), str):
            pem = pozycja["pem"].encode("ascii")
        else:
            raise BladKonfiguracji(f"klucz {kid}: podaj plik_pem albo pem")
        try:
            klucz = wczytaj_klucz_pem(pem)
        except ValueError as blad:
            raise BladKonfiguracji(f"klucz {kid}: {blad}") from None
        rzeczywisty = odcisk_klucza(klucz)
        if rzeczywisty != odcisk:
            raise BladKonfiguracji(
                f"klucz {kid}: odcisk materiału ({rzeczywisty}) różni się od zatwierdzonego "
                f"({odcisk}) - możliwa podmiana klucza, nie uruchamiam"
            )
        wynik.append(ZaufanyKlucz(kid, klucz, odcisk, _data_waznosci(pozycja.get("wazny_do"))))
    if len({k.kid for k in wynik}) != len(wynik):
        raise BladKonfiguracji("klucze: powtórzony kid")
    return wynik


def _wczytaj_wyjscie(dane: Any, profil: str) -> Dict[str, Any]:
    if dane is None:
        return {"typ": "symulacja"}
    if not isinstance(dane, dict) or dane.get("typ") not in ("symulacja", "polecenie"):
        raise BladKonfiguracji("wyjscie.typ: dozwolone 'symulacja' albo 'polecenie'")
    if dane["typ"] == "polecenie":
        programy = ["start", "stop"]
        if profil == "0.2":
            programy.append("odwolanie")
        if "stan_toru" in dane:
            programy.append("stan_toru")
        for nazwa in programy:
            argv = dane.get(nazwa)
            if not isinstance(argv, list) or not argv or not all(isinstance(x, str) and x for x in argv):
                raise BladKonfiguracji(f"wyjscie.{nazwa}: wymagana lista argumentów programu (bez powłoki)")
        if profil == "0.2" and dane["odwolanie"] == dane["start"]:
            raise BladKonfiguracji("wyjscie.odwolanie musi osobno wybierać sygnał ciągły")
        _liczba(dane, "timeout_s", 10, 1, 60)
    return dict(dane)


def wczytaj_konfiguracje(sciezka: Path) -> Konfiguracja:
    try:
        dane = wczytaj_json(sciezka.read_bytes())
    except (OSError, ValueError) as blad:
        raise BladKonfiguracji(f"nie można odczytać konfiguracji {sciezka}: {blad}") from None
    if not isinstance(dane, dict):
        raise BladKonfiguracji("konfiguracja musi być obiektem JSON")
    nieznane = {k for k in dane if k not in _ZNANE_POLA and not k.startswith("_")}
    if nieznane:
        raise BladKonfiguracji(f"nieznane pola konfiguracji: {', '.join(sorted(nieznane))}")
    katalog = sciezka.resolve().parent
    dopusc = dane.get("dopusc_http_lokalny", False) is True
    serwer = sprawdz_adres_serwera(str(dane.get("serwer", "")), dopusc)

    terc = _lista_tekstow(dane, "terc")
    for kod in terc:
        if kod != kod.strip() or _kod(kod) in (None, "PL"):
            raise BladKonfiguracji(
                f"terc: {kod!r} nie jest kodem TERC (2, 4 albo 7 cyfr; gmina z cyfrą rodzaju)"
            )
        if len(kod) < 7:
            log.warning(
                "terc %s: kod %s-cyfrowy. Alert narysowany na mapie niesie kody GMIN, więc to "
                "urządzenie go pominie. Konfiguruj kodem gminy (7 cyfr) - IOT-CONF-039a.",
                kod, len(kod),
            )

    tryb = dane.get("tryb", "obserwacja")
    if tryb not in ("obserwacja", "wykonanie"):
        raise BladKonfiguracji("tryb: dozwolone 'obserwacja' albo 'wykonanie'")
    okres = _liczba(dane, "okres_s", 30, 5, 60)
    if okres > 30:
        log.warning("okres_s=%s: zalecany okres to 30 s (okno startu komendy trwa 180 s)", okres)
    timeout = _liczba(dane, "timeout_s", 10, 1, 30)
    if timeout >= okres:
        raise BladKonfiguracji("timeout_s musi być krótszy niż okres_s")
    plik_stanu = dane.get("plik_stanu")
    if not isinstance(plik_stanu, str) or not plik_stanu:
        raise BladKonfiguracji("plik_stanu: wymagana ścieżka trwałego pliku stanu")
    if dane.get("srodowisko") not in ("demo", "production"):
        raise BladKonfiguracji("srodowisko: wymagane demo albo production")
    if dane.get("klasa_urzadzenia") != "SIREN_CONTROLLER":
        raise BladKonfiguracji("klasa_urzadzenia: wymagane SIREN_CONTROLLER")
    profil = dane.get("profil_iot", "0.1")
    if not isinstance(profil, str) or profil not in SLOWNIKI:
        raise BladKonfiguracji("profil_iot: wymagane 0.1 albo 0.2")
    for nazwa, wersja in (("wersje_profilu", profil), ("wersje_slownika", SLOWNIKI[profil])):
        if nazwa in dane and dane[nazwa] != [wersja]:
            raise BladKonfiguracji(f"{nazwa}: profil {profil} wymaga dokładnie [{wersja}]")

    return Konfiguracja(
        serwer=serwer,
        srodowisko=dane["srodowisko"],
        profil_iot=profil,
        wersje_profilu=[profil],
        wersje_slownika=[SLOWNIKI[profil]],
        klasa_urzadzenia=dane["klasa_urzadzenia"],
        terc=terc,
        klucze=_wczytaj_klucze(dane.get("klucze"), katalog),
        plik_stanu=(katalog / plik_stanu).resolve(),
        tryb=tryb,
        okres_s=okres,
        timeout_s=timeout,
        max_rozjazd_zegara_s=_liczba(dane, "max_rozjazd_zegara_s", 30, 1, 300),
        wyjscie=_wczytaj_wyjscie(dane.get("wyjscie"), profil),
        dopusc_http_lokalny=dopusc,
    )


# ---------------------------------------------------------------------------
# 5. Trwały stan (lastSequence, ETag, historia komend)
# ---------------------------------------------------------------------------

class BladStanu(Exception):
    pass


@dataclass
class Stan:
    ostatnia_sekwencja: int = 0
    ostatni_etag: Optional[str] = None
    feed_wygasa: Optional[str] = None
    komendy: Dict[str, Dict[str, str]] = field(default_factory=dict)
    oczekujace: Dict[str, Dict[str, str]] = field(default_factory=dict)
    obserwacje: Dict[str, Dict[str, str]] = field(default_factory=dict)
    utworzono: str = ""

    strumien: Optional[str] = None
    tombstones: set = field(default_factory=set)
    serwer: Optional[str] = None

    def przypisz_strumien(self, konf: Konfiguracja) -> None:
        # Starszy plik pochodzi wyłącznie z klienta 0.1.
        if self.strumien is None and konf.profil_iot == "0.1":
            self.strumien = konf.strumien
        if self.strumien != konf.strumien:
            raise BladStanu("plik stanu należy do innego strumienia; zainicjalizuj osobny plik")
        # Różne instalacje mogą publikować to samo environment i wersje profilu.
        if self.serwer is not None and self.serwer != konf.serwer:
            raise BladStanu("plik stanu należy do innego serwera; zainicjalizuj osobny plik")
        self.serwer = konf.serwer

    def obsluzona(self, cid: str) -> bool:
        return cid in self.komendy or cid in self.tombstones

    WERSJA_STANU = 2

    def do_json(self) -> dict:
        return {
            "wersja_stanu": self.WERSJA_STANU if self.strumien else 1,
            "utworzono": self.utworzono,
            **({"strumien": self.strumien, "tombstones": sorted(self.tombstones)} if self.strumien else {}),
            **({"serwer": self.serwer} if self.serwer else {}),
            "ostatnia_sekwencja": self.ostatnia_sekwencja,
            "ostatni_etag": self.ostatni_etag,
            "feed_wygasa": self.feed_wygasa,
            "komendy": self.komendy,
            "oczekujace": self.oczekujace,
            "obserwacje": self.obserwacje,
        }

    @classmethod
    def z_json(cls, dane: Any) -> "Stan":
        if not isinstance(dane, dict) or dane.get("wersja_stanu") not in (1, cls.WERSJA_STANU):
            raise BladStanu("nieobsługiwana wersja pliku stanu")
        sekwencja = dane.get("ostatnia_sekwencja")
        if not isinstance(sekwencja, int) or isinstance(sekwencja, bool) or sekwencja < 0:
            raise BladStanu("ostatnia_sekwencja uszkodzona")
        if dane["wersja_stanu"] == 2:
            if (not isinstance(dane.get("strumien"), str)
                    or any(k not in dane for k in ("tombstones", "komendy", "oczekujace", "obserwacje"))):
                raise BladStanu("niekompletny stan strumienia")
            if "serwer" in dane and (not isinstance(dane["serwer"], str) or not dane["serwer"]):
                raise BladStanu("niepoprawny serwer w pliku stanu")
        elif "strumien" in dane or "tombstones" in dane or "serwer" in dane:
            raise BladStanu("niepoprawna tożsamość w historycznym stanie 0.1")
        slowniki = {n: dane.get(n) for n in ("komendy", "oczekujace", "obserwacje")}
        if not all(isinstance(s, dict) for s in slowniki.values()):
            raise BladStanu("historia komend uszkodzona")
        ids = dane.get("tombstones", [])
        if not isinstance(ids, list) or not all(isinstance(x, str) and x for x in ids):
            raise BladStanu("uszkodzony zapis trwałych identyfikatorów")
        if not all(isinstance(r, dict) for d in slowniki.values() for r in d.values()):
            raise BladStanu("uszkodzony rekord historii komend")
        return cls(
            strumien=dane.get("strumien"), tombstones=set(ids), serwer=dane.get("serwer"),
            ostatnia_sekwencja=sekwencja,
            ostatni_etag=dane.get("ostatni_etag"),
            feed_wygasa=dane.get("feed_wygasa"),
            utworzono=str(dane.get("utworzono", "")),
            **slowniki,
        )

    def przytnij(self, teraz: datetime) -> None:
        """Usuwa rekordy po okresie retencji. Nigdy nie zmienia ostatniej sekwencji."""
        for slownik in (self.komendy, self.oczekujace, self.obserwacje):
            for cid in [c for c, r in slownik.items() if _po_retencji(r, teraz)]:
                if slownik is self.komendy and self.strumien and self.strumien.endswith("|0.2|2026.2"):
                    self.tombstones.add(cid)
                del slownik[cid]


def _po_retencji(rekord: Dict[str, str], teraz: datetime) -> bool:
    try:
        return czas_iso(rekord.get("zachowaj_do")) <= teraz
    except ValueError:
        return False  # rekord bez czytelnej daty zostaje - lepiej dłużej niż krócej


def wczytaj_stan(sciezka: Path) -> Stan:
    if not sciezka.exists():
        raise BladStanu(
            f"brak pliku stanu {sciezka}. Pierwszą inicjalizację wykonuje uprawniona obsługa "
            "poleceniem 'inicjalizuj'. Utraty stanu nie traktuje się jak pierwszej instalacji."
        )
    try:
        return Stan.z_json(wczytaj_json(sciezka.read_bytes()))
    except (OSError, ValueError) as blad:
        raise BladStanu(f"plik stanu {sciezka} nieczytelny ({blad}) - odtworzenie wymaga decyzji obsługi") from None


def zapisz_stan(stan: Stan, sciezka: Path) -> None:
    # Sekwencja, ETag i historia muszą przetrwać restart. Zapis tymczasowy leży obok pliku docelowego.
    """Zapis atomowy: plik tymczasowy, fsync, rename, fsync katalogu."""
    tymczasowy = sciezka.with_name(sciezka.name + ".tmp")
    dane = json.dumps(stan.do_json(), ensure_ascii=False, indent=1, sort_keys=True).encode("utf-8")
    with open(tymczasowy, "wb") as plik:
        plik.write(dane)
        plik.flush()
        os.fsync(plik.fileno())
    os.replace(tymczasowy, sciezka)
    try:
        deskryptor = os.open(str(sciezka.parent), os.O_RDONLY)
        try:
            os.fsync(deskryptor)
        finally:
            os.close(deskryptor)
    except OSError:
        raise BladStanu("nie potwierdzono trwałego zapisu katalogu stanu")


# ---------------------------------------------------------------------------
# 6. Ocena feedu - czysta funkcja, bez sieci i bez sterowania
# ---------------------------------------------------------------------------

def _jest_pojemnosc(stan: Stan, nowe_id) -> bool:
    ids = stan.tombstones.union(stan.komendy, nowe_id)
    bajty = len(json.dumps(list(ids), ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
    if len(ids) * 5 >= LIMIT_ID * 4 or bajty * 5 >= LIMIT_BAJTOW_ID * 4:
        log.warning("zdarzenie=POJEMNOSC_HISTORII id=%d bajty=%d", len(ids), bajty)
    return len(ids) <= LIMIT_ID and bajty <= LIMIT_BAJTOW_ID


@dataclass
class Ocena:
    przyjety: bool
    powod: str
    do_uruchomienia: List[dict] = field(default_factory=list)
    oczekujace: List[dict] = field(default_factory=list)
    anulowane: List[str] = field(default_factory=list)
    przetworzone_anulowania: List[str] = field(default_factory=list)
    po_oknie: List[str] = field(default_factory=list)
    pominiete: List[Tuple[str, str]] = field(default_factory=list)
    zachowaj_do: Optional[datetime] = None


def _int(wartosc: Any) -> bool:
    return isinstance(wartosc, int) and not isinstance(wartosc, bool)


def _okno(komenda: dict) -> Tuple[datetime, datetime]:
    return czas_iso(komenda["actionNotBefore"]), czas_iso(komenda["actionNotAfter"])


def _horyzont_retencji(feed: dict) -> datetime:
    """max(feedExpiresAt, actionNotAfter, eventWindow.expiresAt) + 24 h (IOT-CONF-024)."""
    znaczniki = [feed.get("feedExpiresAt")]
    znaczniki += [k.get("actionNotAfter") for k in feed.get("activeCommands", []) if isinstance(k, dict)]
    znaczniki += [z.get("expiresAt") for z in feed.get("eventWindow", []) if isinstance(z, dict)]
    czasy = []
    for znacznik in znaczniki:
        try:
            czasy.append(czas_iso(znacznik))
        except ValueError:
            continue
    return max(czasy) + RETENCJA


def ocen_feed(feed: Any, stan: Stan, konf: Konfiguracja, teraz: datetime) -> Ocena:
    """Weryfikuje feed i kwalifikuje komendy. Kolejność: reference-client.md."""
    if not isinstance(feed, dict):
        return Ocena(False, "niepoprawny_json")
    podpis_ok, przyczyna = sprawdz_podpis(feed, konf.aktywne_klucze(teraz))
    if not podpis_ok:
        return Ocena(False, przyczyna)
    if konf.srodowisko not in ("demo", "production") or konf.profil_iot not in SLOWNIKI:
        return Ocena(False, "konfiguracja_strumienia")
    if konf.klasa_urzadzenia != "SIREN_CONTROLLER" or not konf.terc or any(_kod(k) is None for k in konf.terc):
        return Ocena(False, "konfiguracja_aktuatora")
    if stan.strumien and stan.strumien != konf.strumien:
        return Ocena(False, "inny_strumien_stanu")
    brak = [p for p in WYMAGANE_POLA_FEEDU if p not in feed]
    if brak:
        return Ocena(False, "brak_pol:" + ",".join(brak))
    if feed["profile"] != PROFIL:
        return Ocena(False, f"inny_profil:{feed['profile']}")
    if feed["environment"] != konf.srodowisko:
        return Ocena(False, f"inne_srodowisko:{feed['environment']}")
    if feed["profileVersion"] != konf.profil_iot:
        return Ocena(False, f"nieobslugiwana_wersja_profilu:{feed['profileVersion']}")
    if feed["dictionaryVersion"] != SLOWNIKI[konf.profil_iot]:
        return Ocena(False, f"nieobslugiwana_wersja_slownika:{feed['dictionaryVersion']}")
    if not isinstance(feed["activeCommands"], list) or not isinstance(feed["eventWindow"], list):
        return Ocena(False, "zla_struktura")
    sekwencja = feed["sequence"]
    if not _int(sekwencja) or not 0 <= sekwencja <= 2 ** 53 - 1:
        return Ocena(False, "zla_sekwencja")
    try:
        wygasa = czas_iso(feed["feedExpiresAt"])
        wygenerowano = czas_iso(feed["generatedAt"])
    except ValueError:
        return Ocena(False, "zly_format_czasu")
    if teraz >= wygasa:
        return Ocena(False, "feed_wygasl")
    if wygenerowano - teraz > timedelta(seconds=konf.max_rozjazd_zegara_s):
        return Ocena(False, "feed_z_przyszlosci_sprawdz_zegar")
    if sekwencja == stan.ostatnia_sekwencja:
        return Ocena(False, "kopia_bez_zmian")
    if sekwencja < stan.ostatnia_sekwencja:
        return Ocena(False, "sekwencja_starsza_niz_zapisana")
    if konf.profil_iot == "0.2":
        for cmd in feed["activeCommands"]:
            if not isinstance(cmd, dict) or not isinstance(cmd.get("iotCommandId"), str) or not cmd["iotCommandId"]:
                return Ocena(False, "command-id-missing")
            try:
                od, do = _okno(cmd)
            except (ValueError, KeyError):
                return Ocena(False, "command-window-invalid")
            if od > do:
                return Ocena(False, "command-window-invalid")
            if cmd.get("commandType") == ALL_CLEAR and do - od != timedelta(seconds=300):
                return Ocena(False, "all-clear-window")
            if cmd.get("commandType") == ALL_CLEAR:
                powiazanie = cmd.get("announcedCommandId")
                if not isinstance(powiazanie, str) or not powiazanie or cmd.get("replacesCommandIds") != []:
                    return Ocena(False, "all-clear-reference")
            elif "announcedCommandId" in cmd:
                return Ocena(False, "unexpected-announced-command-id")

    # Dopiero po pełnej weryfikacji: kwalifikacja komend.
    ocena = Ocena(True, "ok", zachowaj_do=_horyzont_retencji(feed))
    komendy = [k for k in feed["activeCommands"] if isinstance(k, dict)]
    komendy.sort(key=lambda k: k["commandSequence"] if _int(k.get("commandSequence")) else float("inf"))

    if konf.profil_iot == "0.2":
        komendy.sort(key=lambda k: {CANCEL_PENDING: 0, START: 1, ALL_CLEAR: 2}.get(str(k.get("commandType")), 3))

    def pomin(komenda: dict, powod: str) -> None:
        ocena.pominiete.append((str(komenda.get("iotCommandId", "?")), powod))

    def podstawa(komenda: dict) -> Optional[str]:
        """Sprawdzenia wspólne. Zwraca przyczynę pominięcia albo None."""
        brak_pol = [p for p in WYMAGANE_POLA_KOMENDY if p not in komenda]
        if brak_pol or not isinstance(komenda["iotCommandId"], str) or not komenda["iotCommandId"]:
            return "komenda_niekompletna"
        if komenda["targetDeviceClass"] != konf.klasa_urzadzenia:
            return f"inna_klasa:{komenda['targetDeviceClass']}"
        if not komenda_obejmuje(komenda, konf.terc):
            return "poza_obszarem"
        para = (str(komenda["commandType"]), str(komenda["signalCode"]))
        if para not in PARY_KOMEND and not (konf.profil_iot == "0.2" and para == (ALL_CLEAR, SYGNAL_ODWOLANIA)):
            return f"nieznana_para:{komenda['commandType']}/{komenda['signalCode']}"
        if ((komenda["commandType"] == START and komenda["capMsgType"] not in ("Alert", "Update"))
                or (komenda["commandType"] == CANCEL_PENDING and komenda["capMsgType"] != "Cancel")):
            return f"capMsgType:{komenda['capMsgType']}"
        if komenda["capStatus"] != "Actual":
            return f"capStatus:{komenda['capStatus']}"
        if komenda["state"] != "Published":
            return f"state:{komenda['state']}"
        try:
            _okno(komenda)
        except ValueError:
            return "zly_format_okna"
        return None

    # Najpierw anulowania oczekujących startów. Używamy replacesCommandIds także wtedy,
    # gdy START pojawił się razem z CANCEL_PENDING w tej samej podpisanej kopii.
    anulowane_teraz = set()
    for komenda in komendy:
        if komenda.get("commandType") != CANCEL_PENDING:
            continue
        cid = komenda.get("iotCommandId")
        if isinstance(cid, str) and stan.obsluzona(cid):
            continue
        powod = podstawa(komenda)
        if powod:
            pomin(komenda, powod)
            continue
        poczatek, koniec = _okno(komenda)
        if teraz < poczatek or teraz > koniec:
            pomin(komenda, "anulowanie_poza_oknem")
            continue
        zastepowane = komenda["replacesCommandIds"]
        for rid in zastepowane if isinstance(zastepowane, list) else []:
            if not isinstance(rid, str) or stan.obsluzona(rid):
                continue  # nieznany albo już rozstrzygnięty START: no-op (IOT-CONF-032/034)
            if (rid in stan.oczekujace and stan.oczekujace[rid].get("typ", START) == START) or any(k.get("iotCommandId") == rid and k.get("commandType") == START
                                             and podstawa(k) is None for k in komendy):
                anulowane_teraz.add(rid)
                if rid not in ocena.anulowane:
                    ocena.anulowane.append(rid)
        ocena.przetworzone_anulowania.append(cid)

    for komenda in komendy:
        if komenda.get("commandType") == CANCEL_PENDING:
            continue
        cid = komenda.get("iotCommandId")
        if isinstance(cid, str) and (stan.obsluzona(cid) or cid in anulowane_teraz):
            continue
        powod = podstawa(komenda)
        if powod:
            pomin(komenda, powod)
            continue
        poczatek, koniec = _okno(komenda)
        if teraz < poczatek:
            ocena.oczekujace.append(komenda)  # ocena ponowna w kolejnej, świeżej kopii
        elif teraz > koniec:
            ocena.po_oknie.append(cid)  # granica włącznie: równo actionNotAfter jeszcze wykonuje
        else:
            ocena.do_uruchomienia.append(komenda)
    return ocena


# ---------------------------------------------------------------------------
# 7. Wyjścia do syreny
# ---------------------------------------------------------------------------

class WyjscieWylaczone:
    """Tryb obserwacji: wyjścia nie są nigdy sterowane."""

    def start(self, cid: str, sygnal: str) -> None:
        raise RuntimeError("wyjścia wyłączone (tryb obserwacji)")

    def stop(self, cid: str) -> None:
        return None


class WyjscieSymulacja:
    """Tylko zapis w dzienniku - do prób logiki bez syreny."""

    def start(self, cid: str, sygnal: str) -> None:
        log.warning("zdarzenie=SYMULACJA_START komenda=%s sygnal=%s", cid, sygnal)

    def stop(self, cid: str) -> None:
        log.warning("zdarzenie=SYMULACJA_STOP komenda=%s", cid)


class WyjsciePolecenie:
    """Uruchamia program integratora (bez powłoki). Kod wyjścia 0 = sukces.

    Program dostaje zmienne IOT_COMMAND_ID i IOT_SIGNAL_CODE. Przykład: skrypt, który
    zwiera przekaźnik na wejściu programu alarmu modulowanego sterownika syreny.
    """

    def __init__(self, start: List[str], stop: List[str], timeout_s: float = 10.0, odwolanie=None, stan_toru=None):
        self._odwolanie = odwolanie
        self._stan_toru = stan_toru
        self._start, self._stop, self._timeout = list(start), list(stop), timeout_s

    def tor_zajety(self) -> bool:
        if self._stan_toru is None:
            return False
        wynik = subprocess.run(self._stan_toru, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                               stderr=subprocess.DEVNULL, timeout=self._timeout, check=False)
        if wynik.returncode not in (0, 1):
            raise RuntimeError(f"stan_toru zakończył się kodem {wynik.returncode}")
        return wynik.returncode == 1

    def _wykonaj(self, argv: List[str], cid: str, sygnal: str) -> None:
        # To granica adaptera dostawcy. Program i argumenty pochodzą z konfiguracji punktu.
        srodowisko = dict(os.environ, IOT_COMMAND_ID=cid, IOT_SIGNAL_CODE=sygnal)
        wynik = subprocess.run(
            argv, env=srodowisko, stdin=subprocess.DEVNULL, capture_output=True,
            timeout=self._timeout, check=False,
        )
        if wynik.returncode != 0:
            raise RuntimeError(
                f"{argv[0]} zakończył się kodem {wynik.returncode}: "
                f"{wynik.stderr.decode('utf-8', 'replace').strip()[:200]}"
            )

    def start(self, cid: str, sygnal: str) -> None:
        if sygnal == SYGNAL_ODWOLANIA:
            if not self._odwolanie:
                raise RuntimeError("brak wyjścia odwołania")
            self._wykonaj(self._odwolanie, cid, sygnal)
        elif sygnal == "SIREN_ALARM_MODULATED_3M":
            self._wykonaj(self._start, cid, sygnal)
        else:
            raise RuntimeError("nieobsługiwany sygnał")

    def stop(self, cid: str) -> None:
        self._wykonaj(self._stop, cid, "")


def zbuduj_wyjscie(opis: Dict[str, Any]):
    if opis.get("typ") == "polecenie":
        return WyjsciePolecenie(opis["start"], opis["stop"], float(opis.get("timeout_s", 10)),
                                opis.get("odwolanie"), opis.get("stan_toru"))
    return WyjscieSymulacja()


class SterownikSyreny:
    """Pilnuje czasu sygnału zegarem monotonicznym i zawsze wywołuje stop."""

    def __init__(self, wyjscie, czas_s: float, timer_factory=threading.Timer,
                 po_zakonczeniu: Optional[Callable[[str, bool, Optional[Exception]], None]] = None):
        self._wyjscie = wyjscie
        self._czas = czas_s
        self._timer_factory = timer_factory
        self._po_zakonczeniu = po_zakonczeniu
        self._blokada = threading.Lock()
        self._aktywna: Optional[str] = None
        self._timer = None
        self.niepotwierdzone_off = False

    def aktywna(self) -> Optional[str]:
        with self._blokada:
            return self._aktywna

    def tor_zajety(self) -> bool:
        if self.aktywna() or self.niepotwierdzone_off:
            return True
        stan_toru = getattr(self._wyjscie, "tor_zajety", None)
        if stan_toru is None:
            return False
        try:
            return stan_toru()
        except (OSError, subprocess.SubprocessError, RuntimeError) as blad:
            log.error("zdarzenie=STAN_TORU_NIEZNANY blad=%s", blad)
            return True

    def uruchom(self, cid: str, sygnal: str) -> None:
        with self._blokada:
            if self.niepotwierdzone_off:
                raise RuntimeError("brak potwierdzenia OFF")
            if self._aktywna:
                raise RuntimeError(f"syrena już aktywna ({self._aktywna})")
            try:
                self._wyjscie.start(cid, sygnal)
                timer = self._timer_factory(self._czas, self._koniec, args=(cid,))
                timer.daemon = True
                self._aktywna, self._timer = cid, timer
                timer.start()
            except Exception:
                self._timer = None
                try:
                    self._wyjscie.stop(cid)
                    self._aktywna = None
                except Exception:
                    self.niepotwierdzone_off = True
                    self._aktywna = cid
                    log.exception("zdarzenie=BLAD_STOP_PO_NIEUDANYM_STARCIE komenda=%s", cid)
                raise

    def _koniec(self, cid: str) -> None:
        blad = None
        with self._blokada:
            if self._aktywna != cid:
                return
            try:
                self._wyjscie.stop(cid)
            except Exception as wyjatek:
                blad = wyjatek
                self.niepotwierdzone_off = True
                log.error("zdarzenie=BLAD_ZAKONCZENIA komenda=%s blad=%s", cid, wyjatek)
            else:
                self._aktywna = None
            self._timer = None
        if self._po_zakonczeniu:
            self._po_zakonczeniu(cid, blad is None, blad)

    def stan_bezpieczny(self) -> Optional[str]:
        """Wyłącza wyjście (start usługi, zamknięcie). Zwraca ID przerwanej komendy."""
        with self._blokada:
            timer, cid = self._timer, self._aktywna
            self._timer = None
            if timer:
                timer.cancel()
            try:
                self._wyjscie.stop(cid or "-")
            except Exception as blad:
                self.niepotwierdzone_off = True
                raise RuntimeError("brak potwierdzenia stanu bezpiecznego OFF") from blad
            self.niepotwierdzone_off = False
            self._aktywna = None
        return cid


# ---------------------------------------------------------------------------
# 8. Transport HTTPS
# ---------------------------------------------------------------------------

class BladSieci(Exception):
    pass


@dataclass
class Odpowiedz:
    status: int
    naglowki: Dict[str, str]
    cialo: bytes


class _BezPrzekierowan(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):  # przekierowanie = błąd konfiguracji
        return None


_OTWIERACZ = urllib.request.build_opener(
    _BezPrzekierowan(), urllib.request.HTTPSHandler(context=ssl.create_default_context())
)


def _rozpakuj(cialo: bytes, kodowanie: str) -> bytes:
    kodowanie = kodowanie.strip().lower()
    if kodowanie in ("", "identity"):
        return cialo
    if kodowanie == "gzip":
        dekompresor = zlib.decompressobj(16 + zlib.MAX_WBITS)
        try:
            wynik = dekompresor.decompress(cialo, MAKS_ODPOWIEDZ + 1)
        except zlib.error as blad:
            raise BladSieci(f"niepoprawny gzip: {blad}") from None
        if len(wynik) > MAKS_ODPOWIEDZ or dekompresor.unconsumed_tail:
            raise BladSieci("odpowiedź po rozpakowaniu przekracza limit")
        if not dekompresor.eof or dekompresor.unused_data:
            raise BladSieci("niepełna albo złożona odpowiedź gzip")
        return wynik
    raise BladSieci(f"nieobsługiwane kodowanie odpowiedzi: {kodowanie}")


def pobierz(url: str, naglowki: Dict[str, str], timeout: float) -> Odpowiedz:
    """GET z weryfikacją TLS (domyślny magazyn certyfikatów), bez przekierowań."""
    zadanie = urllib.request.Request(url, headers=naglowki, method="GET")
    try:
        with _OTWIERACZ.open(zadanie, timeout=timeout) as odpowiedz:
            status, hdr, cialo = odpowiedz.status, odpowiedz.headers, odpowiedz.read(MAKS_ODPOWIEDZ + 1)
    except urllib.error.HTTPError as blad:
        status, hdr = blad.code, blad.headers
        with blad:
            cialo = blad.read(MAKS_ODPOWIEDZ + 1) if blad.fp else b""
    except (urllib.error.URLError, OSError, ssl.SSLError) as blad:
        raise BladSieci(f"{type(blad).__name__}: {getattr(blad, 'reason', blad)}") from None
    if len(cialo) > MAKS_ODPOWIEDZ:
        raise BladSieci("odpowiedź przekracza limit rozmiaru")
    naglowki_odp = {k.lower(): v for k, v in (hdr.items() if hdr else [])}
    # 304 nie ma treści, ale może zawierać nagłówek kodowania reprezentacji 200.
    return Odpowiedz(status, naglowki_odp,
                     _rozpakuj(cialo, naglowki_odp.get("content-encoding", "")) if status == 200 else b"")


def naglowki_zadania(etag: Optional[str] = None) -> Dict[str, str]:
    naglowki = {"Accept": "application/json", "Accept-Encoding": "gzip", "User-Agent": USER_AGENT}
    if etag:
        naglowki["If-None-Match"] = etag
    return naglowki


def _retry_after(wartosc: Optional[str], teraz: datetime) -> Optional[float]:
    if not wartosc:
        return None
    wartosc = wartosc.strip()
    if wartosc.isdigit():
        return float(wartosc)
    try:
        return max(0.0, (email.utils.parsedate_to_datetime(wartosc) - teraz).total_seconds())
    except (TypeError, ValueError):
        return None


def rozjazd_zegara(odpowiedz: Odpowiedz, teraz: datetime) -> Optional[float]:
    """Różnica zegara lokalnego i nagłówka Date serwera w sekundach (None, gdy brak)."""
    try:
        data = email.utils.parsedate_to_datetime(odpowiedz.naglowki["date"])
        return (teraz - data).total_seconds()
    except (KeyError, TypeError, ValueError):
        return None


def _jest_json(odpowiedz: Odpowiedz) -> bool:
    return odpowiedz.naglowki.get("content-type", "").split(";")[0].strip().lower() == "application/json"


# ---------------------------------------------------------------------------
# 9. Odbiornik - pętla pobierania i wykonania
# ---------------------------------------------------------------------------

class Odbiornik:
    def __init__(self, konf: Konfiguracja, *, transport: Callable[..., Odpowiedz] = pobierz,
                 teraz: Callable[[], datetime] = teraz_utc, wyjscie=None,
                 timer_factory=threading.Timer, czas_sygnalu_s: float = CZAS_SYGNALU_S,
                 losowosc: Callable[[], float] = random.random):
        self.konf = konf
        self.transport = transport
        self.teraz = teraz
        self._losowosc = losowosc
        self._blokada = threading.RLock()
        self.stan = wczytaj_stan(konf.plik_stanu)
        self.stan.przypisz_strumien(konf)
        self._odroczona_kopia = None
        self._partia = deque()
        self._sekwencja_partii = 0
        self._awaria_stanu = False
        self._nie_pytaj_przed = 0.0
        self.odczyt_ok = False  # wynik odczytu dla --raz, niezależny od wyniku adaptera
        if konf.tryb == "wykonanie":
            wyjscie = wyjscie if wyjscie is not None else zbuduj_wyjscie(konf.wyjscie)
        else:
            wyjscie = WyjscieWylaczone()
        self.syrena = SterownikSyreny(wyjscie, czas_sygnalu_s, timer_factory, self._po_zakonczeniu)
        self._bledy = 0
        self._zalogowane: set = set()

    # -- stan ---------------------------------------------------------------
    def _zapisz(self) -> None:
        try:
            zapisz_stan(self.stan, self.konf.plik_stanu)
        except (OSError, BladStanu) as blad:
            self._awaria_stanu = True
            raise BladStanu("nie potwierdzono zapisu stanu; wykonanie zablokowane") from blad

    def _rekord(self, decyzja: str, zachowaj_do: datetime, **dodatkowe: str) -> Dict[str, str]:
        rekord = {"decyzja": decyzja, "czas": iso(self.teraz()), "zachowaj_do": iso(zachowaj_do)}
        rekord.update(dodatkowe)
        return rekord

    def przygotuj(self) -> None:
        """Po starcie: niepewny wynik nie jest sukcesem i nie jest ponawiany; wyjście wyłączone."""
        with self._blokada:
            zmiana = False
            for cid, rekord in self.stan.komendy.items():
                if rekord.get("decyzja") in ("w_trakcie", "uruchomiono"):
                    rekord["decyzja"] = "wynik_nieznany"
                    zmiana = True
                    log.warning("zdarzenie=WYNIK_NIEZNANY komenda=%s (przerwana praca; bez ponownej emisji)", cid)
            if zmiana:
                self._zapisz()
        self.syrena.stan_bezpieczny()

    def zamknij(self) -> None:
        przerwana = self.syrena.stan_bezpieczny()
        if przerwana:
            with self._blokada:
                rekord = self.stan.komendy.get(przerwana)
                if rekord:
                    rekord["decyzja"] = "przerwano_przy_zamknieciu"
                    self._zapisz()
            log.warning("zdarzenie=SYGNAL_PRZERWANY komenda=%s (zamknięcie usługi)", przerwana)

    def _po_zakonczeniu(self, cid: str, sukces: bool, blad: Optional[Exception]) -> None:
        with self._blokada:
            rekord = self.stan.komendy.get(cid)
            if rekord:
                rekord["decyzja"] = "zakonczono" if sukces else "blad_zakonczenia"
                rekord["zakonczono"] = iso(self.teraz())
                if blad:
                    rekord["blad"] = str(blad)[:200]
                self._zapisz()
        log.warning("zdarzenie=%s komenda=%s", "KONIEC_SYGNALU" if sukces else "BLAD_ZAKONCZENIA", cid)

    # -- jeden cykl -----------------------------------------------------------
    def jeden_cykl(self) -> float:
        """Pobiera i przetwarza feed raz. Zwraca czas do następnego pobrania [s]."""
        self.odczyt_ok = False
        if self._awaria_stanu:
            raise BladStanu("nie potwierdzono zapisu stanu; wykonanie zablokowane")
        teraz = self.teraz()
        etag = None
        termin_kopii = teraz
        if self._odroczona_kopia:
            poprzedni_feed, odroczony_etag = self._odroczona_kopia
            termin_kopii = czas_iso(poprzedni_feed["feedExpiresAt"])
            if teraz < termin_kopii:
                etag = odroczony_etag
            else:
                log.warning("zdarzenie=BEZ_EMISJI powod=odroczona_kopia_wygasla")
                self._odroczona_kopia = None
        elif self.stan.ostatni_etag and self.stan.feed_wygasa:
            termin_kopii = czas_iso(self.stan.feed_wygasa)
            if teraz < termin_kopii:
                etag = self.stan.ostatni_etag
        try:
            odp = self.transport(self.konf.adres(SCIEZKA_FEED), naglowki_zadania(etag), self.konf.timeout_s)
        except BladSieci as blad:
            self._porzuc_odroczone()
            return self._awaria("blad_sieci", str(blad))

        teraz = self.teraz()
        if odp.status == 304:
            if not etag or teraz >= termin_kopii:
                return self._awaria("http_304", "brak ważnej kopii dla odpowiedzi warunkowej")
            self.odczyt_ok = True
            log.debug("zdarzenie=HTTP_304 bez nowej treści")
            self._bledy = 0
            # Lokalny zegar wznawia oczekującą kopertę niezależnie od odpowiedzi 304.
            return self.konf.okres_s
        if odp.status != 200:
            self._porzuc_odroczone()
        if odp.status == 429:
            czekaj = _retry_after(odp.naglowki.get("retry-after"), teraz) or self.konf.okres_s
            log.warning("zdarzenie=HTTP_429 retry_after=%.0f s - sprawdź liczbę urządzeń za wspólnym adresem", czekaj)
            czekaj = max(czekaj, self.konf.okres_s)
            self._nie_pytaj_przed = time.monotonic() + czekaj
            return czekaj
        if odp.status >= 500:
            czekaj = self._awaria(f"http_{odp.status}", "serwer niedostępny")
            if odp.status == 503:
                czekaj = max(czekaj, _retry_after(odp.naglowki.get("retry-after"), teraz) or 0)
                self._nie_pytaj_przed = time.monotonic() + czekaj
            return czekaj
        if odp.status == 406:
            return self._awaria("http_406", "serwer odrzucił format - sprawdź nagłówek Accept")
        if odp.status != 200:
            return self._awaria(f"http_{odp.status}", "błąd dostępu albo konfiguracji adresu")
        if not _jest_json(odp):
            self._odroczona_kopia = None
            return self._awaria("nie_json", f"Content-Type={odp.naglowki.get('content-type')} (strona logowania? proxy?)")

        rozjazd = rozjazd_zegara(odp, teraz)
        if ((rozjazd is None and self.konf.srodowisko == "production")
                or (rozjazd is not None and abs(rozjazd) > self.konf.max_rozjazd_zegara_s)):
            self._porzuc_odroczone()
            log.error("zdarzenie=ZEGAR_NIEWIARYGODNY rozjazd=%s s - sprawdź Date i NTP", rozjazd)
            return self.konf.okres_s

        try:
            feed = wczytaj_json(odp.cialo)
        except ValueError as blad:
            self._odroczona_kopia = None
            return self._awaria("zly_json", str(blad))

        self._przetworz(feed, odp.naglowki.get("etag"))
        return self.konf.okres_s

    def _przetworz(self, feed, etag) -> None:
        with self._blokada:
            if self._awaria_stanu:
                raise BladStanu("nie potwierdzono zapisu stanu; wykonanie zablokowane")
            ocena = ocen_feed(feed, self.stan, self.konf, self.teraz())
            self._bledy = 0
            if not ocena.przyjety:
                self._odroczona_kopia = None
                self.odczyt_ok = ocena.powod == "kopia_bez_zmian"
                poziom = logging.DEBUG if self.odczyt_ok else logging.WARNING
                log.log(poziom, "zdarzenie=FEED_ODRZUCONY powod=%s sekwencja=%s", ocena.powod,
                        feed.get("sequence") if isinstance(feed, dict) else "?")
                return
            if self._odroczona_kopia:
                starsza, _ = self._odroczona_kopia
                if feed["sequence"] < starsza["sequence"] or (feed["sequence"] == starsza["sequence"] and feed != starsza):
                    log.warning("zdarzenie=FEED_ODRZUCONY powod=konflikt_odroczonej_sekwencji")
                    return
            self._odroczona_kopia = None
            self._potwierdz_partie(feed, ocena)
            self._zastosuj(ocena, feed, etag)
            self.odczyt_ok = self.stan.ostatnia_sekwencja == feed["sequence"] or self._odroczona_kopia is not None

    def _awaria(self, powod: str, opis: str) -> float:
        indeks = min(self._bledy, len(ODSTEPY_AWARYJNE_S) - 1)
        self._bledy += 1
        czekaj = max(self.konf.okres_s, ODSTEPY_AWARYJNE_S[indeks]) * (0.9 + 0.2 * self._losowosc())
        log.error("zdarzenie=BLAD_KANALU powod=%s opis=%s ponowienie_za=%.0f s", powod, opis, czekaj)
        return czekaj

    def _loguj_raz(self, cid: str, powod: str) -> None:
        if (cid, powod) in self._zalogowane:
            return
        if len(self._zalogowane) > 10000:
            self._zalogowane.clear()
        self._zalogowane.add((cid, powod))
        log.info("zdarzenie=KOMENDA_POMINIETA komenda=%s powod=%s", cid, powod)

    def _zastosuj(self, ocena: Ocena, feed: dict, etag: Optional[str]) -> None:
        nowy_profil = self.konf.profil_iot == "0.2"
        if nowy_profil and self.konf.tryb == "wykonanie" and (self._partia or self.syrena.tor_zajety()):
            self._odrocz(feed, etag)
            return
        stan = replace(self.stan, komendy=self.stan.komendy.copy(), oczekujace=self.stan.oczekujace.copy(),
                       obserwacje=self.stan.obserwacje.copy(), tombstones=self.stan.tombstones.copy())
        partia = []
        horyzont = ocena.zachowaj_do
        retencja = {}
        if nowy_profil:
            for komenda in feed["activeCommands"]:
                retencja[komenda["iotCommandId"]] = czas_iso(komenda["actionNotAfter"]) + RETENCJA + timedelta(seconds=180)
            nowe_id = set(ocena.anulowane + ocena.przetworzone_anulowania)
            if self.konf.tryb == "wykonanie":
                nowe_id.update(k["iotCommandId"] for k in ocena.do_uruchomienia)
            if not _jest_pojemnosc(stan, nowe_id):
                log.error("zdarzenie=FEED_ODRZUCONY powod=capacity-exceeded")
                return

        for cid in ocena.anulowane:
            ocz = stan.oczekujace.pop(cid, {})
            termin = (czas_iso(ocz["zachowaj_do"]) if nowy_profil and "zachowaj_do" in ocz
                      else retencja.get(cid, horyzont))
            stan.komendy[cid] = self._rekord("anulowana", termin)
            log.warning("zdarzenie=START_ANULOWANY komenda=%s", cid)
        for cid in ocena.przetworzone_anulowania:
            stan.komendy[cid] = self._rekord("anulowanie_przetworzone", retencja.get(cid, horyzont))
        for cid in ocena.po_oknie:
            stan.oczekujace.pop(cid, None)
            if not nowy_profil:
                stan.komendy[cid] = self._rekord("po_oknie", horyzont)
            self._loguj_raz(cid, "po_oknie")
        for komenda in ocena.oczekujace:
            cid = komenda["iotCommandId"]
            if cid not in stan.oczekujace:
                log.info("zdarzenie=KOMENDA_OCZEKUJE komenda=%s od=%s", cid, komenda["actionNotBefore"])
            stan.oczekujace[cid] = self._rekord("oczekuje", retencja.get(cid, horyzont),
                                                actionNotBefore=komenda["actionNotBefore"], typ=komenda["commandType"])
        for cid, powod in ocena.pominiete:
            self._loguj_raz(cid, powod)
        for komenda in ocena.do_uruchomienia:
            cid = komenda["iotCommandId"]
            if stan.obsluzona(cid):
                continue
            sygnal = komenda["signalCode"]
            termin = retencja.get(cid, horyzont)
            if self.konf.tryb == "wykonanie":
                stan.oczekujace.pop(cid, None)
                stan.komendy[cid] = self._rekord("w_trakcie", termin, sygnal=sygnal)
                partia.append(komenda)
            elif cid not in stan.obserwacje:
                stan.obserwacje[cid] = self._rekord("zakwalifikowana_w_obserwacji", termin, sygnal=sygnal)
                log.warning("zdarzenie=OBSERWACJA komenda=%s sygnal=%s", cid, sygnal)

        wygasa = czas_iso(feed["feedExpiresAt"])
        stan.ostatnia_sekwencja = feed["sequence"]
        stan.ostatni_etag = etag
        stan.feed_wygasa = feed["feedExpiresAt"]
        stan.przytnij(self.teraz())
        if self.teraz() >= wygasa:
            log.warning("zdarzenie=FEED_ODRZUCONY powod=feed_wygasl")
            return
        # Jedno atomowe zatwierdzenie kursora i wszystkich ID przed pierwszym adapterem.
        self.stan = stan
        self._zapisz()
        self._sekwencja_partii = feed["sequence"]
        self._partia.extend((k, wygasa) for k in partia)
        log.debug("zdarzenie=FEED_PRZYJETY sekwencja=%s komend=%d", feed["sequence"], len(feed["activeCommands"]))
        self._wykonaj_partie()

    def _odrocz(self, feed: dict, etag: Optional[str]) -> None:
        self._odroczona_kopia = feed, etag
        log.info("zdarzenie=ODROCZONO powod=tor_zajety sekwencja=%s", feed["sequence"])

    def _potwierdz_partie(self, feed: dict, ocena: Ocena) -> None:
        """Potwierdza nadal oczekujące lokalne zlecenia, zachowując ich pierwotne okna."""
        if not self._partia or feed["sequence"] <= self._sekwencja_partii:
            return
        self._sekwencja_partii = feed["sequence"]
        aktywne = {}
        for k in feed["activeCommands"]:
            cid = k["iotCommandId"]
            aktywne[cid] = None if cid in aktywne else k
        poprawne_anulowania = set(ocena.przetworzone_anulowania)
        anulowane = set()
        for k in aktywne.values():
            if k and k["iotCommandId"] in poprawne_anulowania and isinstance(k["replacesCommandIds"], list):
                anulowane.update(x for x in k["replacesCommandIds"] if isinstance(x, str))

        nowa_partia = deque()
        zmiana = False
        for komenda, wygasa in self._partia:
            cid = komenda["iotCommandId"]
            if komenda["commandType"] == START and cid in anulowane:
                self.stan.komendy[cid]["decyzja"] = "anulowana"
                log.warning("zdarzenie=START_ANULOWANY komenda=%s", cid)
                zmiana = True
                continue
            kolejna = aktywne.get(cid)
            if kolejna is not None and kolejna.keys() == komenda.keys():
                # Dla START producent ustawia createdAt na generatedAt każdej kopii.
                zmienne = {"commandSequence", "createdAt"} if komenda["commandType"] == START else {"commandSequence"}
                if ({k: v for k, v in kolejna.items() if k not in zmienne}
                        == {k: v for k, v in komenda.items() if k not in zmienne}):
                    wygasa = czas_iso(feed["feedExpiresAt"])
            nowa_partia.append((komenda, wygasa))
        self._partia = nowa_partia
        if zmiana:
            self._zapisz()

    def _porzuc_odroczone(self):
        self._odroczona_kopia = None
        with self._blokada:
            if self._partia:
                while self._partia:
                    komenda, _ = self._partia.popleft()
                    self.stan.komendy[komenda["iotCommandId"]]["decyzja"] = "kanal_niedostepny_przed_wyjsciem"
                self._zapisz()

    def sprawdz_odroczenie(self) -> None:
        """Zegar lokalny wznawia po zwolnieniu toru. Restart nie odtwarza kolejki zleceń."""
        with self._blokada:
            if self._awaria_stanu:
                raise BladStanu("nie potwierdzono zapisu stanu")
            self._wykonaj_partie()
            if not self._odroczona_kopia:
                return
            feed, etag = self._odroczona_kopia
            if self.teraz() >= czas_iso(feed["feedExpiresAt"]):
                log.warning("zdarzenie=BEZ_EMISJI powod=odroczona_kopia_wygasla")
                self._odroczona_kopia = None
            elif not self._partia and not self.syrena.tor_zajety():
                self._przetworz(feed, etag)

    def _wykonaj_partie(self) -> None:
        while self._partia:
            komenda, wygasa = self._partia[0]
            cid, sygnal = komenda["iotCommandId"], komenda["signalCode"]
            od, do = _okno(komenda)
            rekord = self.stan.komendy[cid]
            # Odczyt stanu adaptera może trwać. Sprawdzamy UTC również po jego zakończeniu.
            zajety = self.syrena.tor_zajety()
            teraz = self.teraz()
            if teraz < od or teraz > do or teraz >= wygasa:
                rekord["decyzja"] = "po_oknie"
                self._loguj_raz(cid, "po_oknie_przed_wykonaniem")
            elif zajety and self.konf.profil_iot == "0.2":
                return
            elif zajety:
                rekord["decyzja"] = "zbieg_z_aktywnym_sygnalem"
                log.warning("zdarzenie=ZBIEG_KOMEND komenda=%s", cid)
            else:
                try:
                    self.syrena.uruchom(cid, sygnal)
                    rekord["decyzja"] = "uruchomiono"
                    log.warning("zdarzenie=START_SYRENY komenda=%s sygnal=%s", cid, sygnal)
                except Exception as blad:
                    rekord.update(decyzja="blad_sterowania", blad=str(blad)[:200])
                    log.error("zdarzenie=BLAD_STEROWANIA komenda=%s blad=%s", cid, blad)
            self._partia.popleft()
            self._zapisz()

    # -- praca ciągła ----------------------------------------------------------
    def petla(self, stop: threading.Event) -> None:
        """Początki pobrań co okres_s; faza losowa, żeby urządzenia nie pytały równocześnie."""
        nastepny = time.monotonic() + self._losowosc() * self.konf.okres_s
        while not stop.is_set():
            pozostalo = nastepny - time.monotonic()
            if pozostalo > 0:
                self.sprawdz_odroczenie()
                # Stan toru ma osobny zegar; sprawdzanie go nie zagęszcza żądań HTTP.
                stop.wait(min(pozostalo, 1.0 if self._odroczona_kopia or self._partia else 86400))
                continue
            poczatek = time.monotonic()
            try:
                opoznienie = self.jeden_cykl()
            except BladStanu:
                raise
            except Exception:  # noqa: BLE001 - błąd jednego cyklu nie może zatrzymać odbiornika
                log.exception("zdarzenie=BLAD_CYKLU")
                opoznienie = self._awaria("wyjatek", "szczegóły powyżej")
            nastepny = max(poczatek + opoznienie, self._nie_pytaj_przed)


# ---------------------------------------------------------------------------
# 10. Polecenia
# ---------------------------------------------------------------------------

def _pobierz_json(url: str, timeout: float, transport=pobierz) -> Tuple[Odpowiedz, Any]:
    odp = transport(url, naglowki_zadania(), timeout)
    if odp.status != 200 or not _jest_json(odp):
        raise BladSieci(f"{url}: HTTP {odp.status}, Content-Type={odp.naglowki.get('content-type')}")
    dane = wczytaj_json(odp.cialo)
    if not isinstance(dane, dict):
        raise BladSieci(f"{url}: oczekiwano obiektu JSON")
    return odp, dane


def _metadane_kluczy(dane: dict) -> bool:
    return (dane.get("alg") == "Ed25519" and dane.get("environment") in ("production", "demo")
            and isinstance(dane.get("current"), dict) and isinstance(dane.get("previous"), list))


def _odcisk_wpisu(wpis: dict) -> str:
    pem = wpis.get("publicKeyPem")
    if not isinstance(pem, str):
        raise ValueError("brak publicKeyPem")
    return odcisk_klucza(wczytaj_klucz_pem(pem.encode("ascii")))


def polecenie_klucz(serwer: str, zapisz_do: Optional[Path], transport=pobierz,
                    teraz: Callable[[], datetime] = teraz_utc) -> int:
    _, dane = _pobierz_json(serwer + SCIEZKA_KLUCZ, 10, transport)
    print(f"Serwer: {serwer}  środowisko: {dane.get('environment')}  algorytm: {dane.get('alg')}")
    if not _metadane_kluczy(dane):
        print("Niepoprawne metadane zestawu kluczy")
        return 1
    wpisy = [("bieżący", dane["current"])] + [("poprzedni", w) for w in dane["previous"]]
    kod = 0
    for rola, wpis in wpisy:
        if not isinstance(wpis, dict) or not isinstance(wpis.get("kid"), str) or not wpis["kid"]:
            print(f"  [{rola}] brak kid")
            kod = 1
            continue
        try:
            odcisk = _odcisk_wpisu(wpis)
            termin = _data_waznosci(wpis.get("retiresAt"))
        except (ValueError, BladKonfiguracji) as blad:
            print(f"  [{rola}] {wpis.get('kid')}: materiał nieczytelny ({blad})")
            kod = 1
            continue
        zgodny = odcisk == str(wpis.get("fingerprintSha256", "")).lower()
        wycofany = termin is not None and termin <= teraz()
        print(f"  [{rola}] kid={wpis.get('kid')} aktywowany={wpis.get('activatedAt')} "
              f"wycofanie={wpis.get('retiresAt') or '-'}{'  (WYCOFANY - nie dodawać)' if wycofany else ''}")
        print(f"      odcisk SHA-256 SPKI DER: {odcisk} "
              f"({'zgodny z deklarowanym' if zgodny else 'NIEZGODNY z deklarowanym'})")
        if not zgodny or (wycofany and rola == "bieżący"):
            kod = 1
        if zapisz_do and zgodny and not wycofany:
            kid = wpis.get("kid")
            if not isinstance(kid, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}", kid):
                print("      niepoprawna nazwa klucza do zapisu")
                kod = 1
                continue
            zapisz_do.mkdir(parents=True, exist_ok=True)
            plik = zapisz_do / f"{kid}.pem"
            pem = wpis["publicKeyPem"].strip() + "\n"
            try:
                with plik.open("x", encoding="ascii") as nowy:
                    nowy.write(pem)
            except FileExistsError:
                if plik.is_symlink() or not plik.is_file() or plik.read_text(encoding="ascii").strip() != pem.strip():
                    print(f"      plik {plik} już istnieje i wymaga przeglądu")
                    kod = 1
                continue
            print(f"      zapisano: {plik}")
    print("\nPrzed wpisaniem klucza do konfiguracji potwierdź odcisk POZA tym kanałem "
          "(administrator KG PSP / koordynator SOIA). Odpowiedź serwera nie jest zatwierdzeniem.")
    return kod


def _zgodny_slownik(dane: dict, konf: Konfiguracja) -> bool:
    klasy = dane.get("deviceClasses")
    kody = dane.get("signalCodes")
    wymagane = {kod for _, kod in PARY_KOMEND}
    if konf.profil_iot == "0.2":
        wymagane.add(SYGNAL_ODWOLANIA)
    return (isinstance(klasy, list) and konf.klasa_urzadzenia in klasy
            and isinstance(kody, list) and all(kod in kody for kod in wymagane))


def polecenie_sprawdz(konf: Konfiguracja, transport=pobierz, teraz: Callable[[], datetime] = teraz_utc) -> int:
    wyniki: List[bool] = []

    def wynik(ok: bool, opis: str) -> None:
        wyniki.append(ok)
        print(("[ OK ] " if ok else "[BŁĄD] ") + opis)

    print(f"Źródło: {konf.adres(SCIEZKA_FEED)}  środowisko: {konf.srodowisko}")
    try:
        _, profil = _pobierz_json(konf.adres(SCIEZKA_PROFIL), konf.timeout_s, transport)
        wynik(profil.get("profile") == PROFIL and profil.get("profileVersion") in konf.wersje_profilu
              and profil.get("direction") == "one-way" and profil.get("readOnly") is True
              and profil.get("executionProof") == "not-provided-by-feed" and _zgodny_slownik(profil, konf),
              f"profil {profil.get('profile')} {profil.get('profileVersion')}, odczyt jednokierunkowy, klasa i sygnały")
        _, slowniki = _pobierz_json(konf.adres(SCIEZKA_SLOWNIKI), konf.timeout_s, transport)
        wynik(slowniki.get("dictionaryVersion") in konf.wersje_slownika and _zgodny_slownik(slowniki, konf),
              f"słownik {slowniki.get('dictionaryVersion')}, klasa {konf.klasa_urzadzenia} i sygnały")
        _, klucze = _pobierz_json(konf.adres(SCIEZKA_KLUCZ), konf.timeout_s, transport)
        if not _metadane_kluczy(klucze) or klucze.get("environment") != konf.srodowisko:
            raise ValueError("zestaw kluczy: błędna struktura, środowisko lub algorytm")
        wpis = klucze["current"]
        kid = wpis.get("kid")
        odcisk = _odcisk_wpisu(wpis)
        chwila = teraz()
        termin = _data_waznosci(wpis.get("retiresAt"))
        lokalny = konf.aktywne_klucze(chwila).get(kid) if isinstance(kid, str) else None
        wynik(lokalny is not None and (termin is None or chwila < termin)
              and odcisk == odcisk_klucza(lokalny) == str(wpis.get("fingerprintSha256")).lower(),
              f"bieżący klucz Ed25519 kid={kid}, SHA-256 SPKI DER={odcisk} (API i konfiguracja)")
    except (BladSieci, BladKonfiguracji, ValueError) as blad:
        wynik(False, f"odczyt metadanych: {blad}")

    try:
        odp = transport(konf.adres(SCIEZKA_FEED), naglowki_zadania(), konf.timeout_s)
    except BladSieci as blad:
        wynik(False, f"pobranie feedu: {blad}")
        return 1
    wynik(odp.status == 200 and _jest_json(odp), f"feed: HTTP {odp.status}, {odp.naglowki.get('content-type')}")
    if odp.status != 200 or not _jest_json(odp):
        return 1
    chwila = teraz()
    rozjazd = rozjazd_zegara(odp, chwila)
    wynik(rozjazd is not None and abs(rozjazd) <= konf.max_rozjazd_zegara_s,
          f"zegar urządzenia względem nagłówka Date: {rozjazd if rozjazd is None else round(rozjazd, 1)} s")
    try:
        feed = wczytaj_json(odp.cialo)
    except ValueError as blad:
        wynik(False, f"JSON feedu: {blad}")
        return 1
    ocena = ocen_feed(feed, Stan(), konf, chwila)
    wynik(ocena.przyjety, f"weryfikacja feedu (profil, środowisko, wersje, czas, podpis): {ocena.powod}")
    if ocena.przyjety:
        print(f"       sekwencja={feed['sequence']} wygenerowano={feed['generatedAt']} "
              f"ważny_do={feed['feedExpiresAt']} kid={feed['signature'].get('kid')}")
        print(f"       activeCommands={len(feed['activeCommands'])} eventWindow={len(feed['eventWindow'])}")
        for komenda in ocena.do_uruchomienia:
            print(f"       KWALIFIKUJE SIĘ DO WYKONANIA: {komenda['iotCommandId']}")
        for komenda in ocena.oczekujace:
            print(f"       oczekuje na okno: {komenda['iotCommandId']}")
        for cid, powod in ocena.pominiete:
            print(f"       pominięta: {cid} ({powod})")
    print(f"TERC urządzenia: {konf.terc}  tryb: {konf.tryb}")
    return 0 if all(wyniki) else 1


def polecenie_inicjalizuj(konf: Konfiguracja, wymus: bool, transport=pobierz,
                          teraz: Callable[[], datetime] = teraz_utc) -> int:
    with _zablokuj(konf.plik_stanu):
        return _inicjalizuj_z_blokada(konf, wymus, transport, teraz)


def _inicjalizuj_z_blokada(konf, wymus, transport, teraz):
    # Pierwszy odczyt wyznacza punkt startowy historii. Komendy obecne w kopii są zastane.
    sciezka = konf.plik_stanu
    poprzedni = None
    if sciezka.exists():
        if not wymus:
            print(f"Plik stanu {sciezka} już istnieje. Ponowna inicjalizacja wymaga --wymus "
                  "i decyzji uprawnionej obsługi.", file=sys.stderr)
            return 2
        try:
            poprzedni = wczytaj_stan(sciezka)
        except BladStanu as blad:
            log.warning("Poprzedni stan nieczytelny (%s) - historia zostanie odtworzona z bieżącego feedu", blad)
        if poprzedni is not None:
            poprzedni.przypisz_strumien(konf)
        elif konf.profil_iot == "0.2":
            raise BladStanu("uszkodzony stan 0.2: odtwórz kopię z trwałymi ID")
    odp = transport(konf.adres(SCIEZKA_FEED), naglowki_zadania(), konf.timeout_s)
    if odp.status != 200 or not _jest_json(odp):
        print(f"Nie można pobrać feedu: HTTP {odp.status}", file=sys.stderr)
        return 1
    feed = wczytaj_json(odp.cialo)
    chwila = teraz()
    rozjazd = rozjazd_zegara(odp, chwila)
    if rozjazd is None or abs(rozjazd) > konf.max_rozjazd_zegara_s:
        print("Brak wiarygodnego czasu HTTP. Sprawdź nagłówek Date i synchronizację zegara.", file=sys.stderr)
        return 1
    ocena = ocen_feed(feed, Stan(), konf, chwila)
    if not ocena.przyjety:
        print(f"Feed odrzucony ({ocena.powod}) - stan nie został utworzony", file=sys.stderr)
        return 1
    stan = poprzedni or Stan(strumien=konf.strumien, serwer=konf.serwer)
    stan.utworzono = stan.utworzono or iso(chwila)
    if feed["sequence"] < stan.ostatnia_sekwencja:
        print("Feed starszy od zachowanego stanu.", file=sys.stderr)
        return 1
    stan.ostatnia_sekwencja = feed["sequence"]
    stan.ostatni_etag = odp.naglowki.get("etag")
    stan.feed_wygasa = feed["feedExpiresAt"]
    horyzont = ocena.zachowaj_do or chwila + RETENCJA
    zastane = 0
    pary = PARY_KOMEND | ({(ALL_CLEAR, SYGNAL_ODWOLANIA)} if konf.profil_iot == "0.2" else set())
    kandydaci = [
        k for k in feed["activeCommands"]
        if isinstance(k, dict) and k.get("state") == "Published" and k.get("capStatus") == "Actual"
        and isinstance(k.get("iotCommandId"), str) and k["iotCommandId"]
        and (str(k.get("commandType")), str(k.get("signalCode"))) in pary
        and k.get("targetDeviceClass") == konf.klasa_urzadzenia and komenda_obejmuje(k, konf.terc)
    ]
    if konf.profil_iot == "0.2" and not _jest_pojemnosc(stan, (k["iotCommandId"] for k in kandydaci)):
        raise BladStanu("capacity-exceeded")
    for komenda in kandydaci:
        cid = komenda["iotCommandId"]
        if konf.profil_iot == "0.2":
            horyzont = czas_iso(komenda["actionNotAfter"]) + RETENCJA + timedelta(seconds=180)
        if not stan.obsluzona(cid):
            stan.komendy[cid] = {"decyzja": "zastana_przy_inicjalizacji", "czas": iso(chwila),
                                 "zachowaj_do": iso(horyzont)}
            zastane += 1
    if teraz() >= czas_iso(feed["feedExpiresAt"]):
        print("Kopia wygasła podczas inicjalizacji.", file=sys.stderr)
        return 1
    if sciezka.exists():
        kopia = sciezka.with_name(f"{sciezka.name}.bak-{teraz().strftime('%Y%m%dT%H%M%S%fZ')}")
        shutil.copy2(sciezka, kopia)
        print(f"Kopia poprzedniego stanu: {kopia}")
    zapisz_stan(stan, sciezka)
    print(f"Utworzono stan {sciezka}: sekwencja={stan.ostatnia_sekwencja}, "
          f"komendy zastane (nie zostaną wykonane)={zastane}")
    return 0


def _zablokuj(sciezka_stanu: Path):
    plik = open(sciezka_stanu.with_name(sciezka_stanu.name + ".lock"), "w")
    try:
        fcntl.flock(plik, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        plik.close()
        raise BladStanu("inna instancja odbiornika używa tego pliku stanu") from None
    return plik


def polecenie_uruchom(konf: Konfiguracja, raz: bool) -> int:
    blokada = _zablokuj(konf.plik_stanu)
    try:
        odbiornik = Odbiornik(konf)
        odbiornik.przygotuj()
        stop = threading.Event()
        for sygnal_systemowy in (signal.SIGTERM, signal.SIGINT):
            signal.signal(sygnal_systemowy, lambda *_: stop.set())
        log.info("zdarzenie=START_USLUGI wersja=%s tryb=%s terc=%s okres=%.0fs klucze=%s serwer=%s",
                 WERSJA, konf.tryb, ",".join(konf.terc), konf.okres_s,
                 ",".join(k.kid for k in konf.klucze), konf.serwer)
        try:
            if raz:
                odbiornik.jeden_cykl()
                # Jedno pobranie nadal pozwala zleconemu cyklowi zakończyć sygnał.
                while odbiornik.syrena.aktywna() or odbiornik._odroczona_kopia or odbiornik._partia:
                    if odbiornik.syrena.niepotwierdzone_off or stop.wait(0.25):
                        break
                    odbiornik.sprawdz_odroczenie()
                if not odbiornik.odczyt_ok or odbiornik._awaria_stanu:
                    return 1
            else:
                odbiornik.petla(stop)
        finally:
            odbiornik.zamknij()
            log.info("zdarzenie=STOP_USLUGI")
    finally:
        blokada.close()
    return 0


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Odbiornik publicznego IoT Feed PL-CAP (wariant A).")
    parser.add_argument("--debug", action="store_true", help="szczegółowy dziennik")
    parser.add_argument("--wersja", action="version", version=WERSJA)
    pod = parser.add_subparsers(dest="polecenie", required=True)
    p_klucz = pod.add_parser("klucz", help="pobierz klucze publiczne do potwierdzenia poza pasmem")
    p_klucz.add_argument("--serwer", default="https://alarm.gov.pl")
    p_klucz.add_argument("--zapisz-do", type=Path, help="katalog na pliki PEM (bez kluczy wycofanych)")
    for nazwa, opis in (("sprawdz", "jednorazowa diagnostyka (niczego nie zmienia)"),
                        ("inicjalizuj", "pierwsze utworzenie trwałego stanu"),
                        ("uruchom", "praca ciągła")):
        p = pod.add_parser(nazwa, help=opis)
        p.add_argument("--konfiguracja", "-k", type=Path, required=True)
        if nazwa == "inicjalizuj":
            p.add_argument("--wymus", action="store_true", help="ponowna inicjalizacja (kopia starego stanu)")
        if nazwa == "uruchom":
            p.add_argument("--raz", action="store_true", help="jeden cykl i koniec")
    argumenty = parser.parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if argumenty.debug else logging.INFO,
                        format="%(asctime)s %(levelname)s %(message)s")
    try:
        if argumenty.polecenie == "klucz":
            serwer = sprawdz_adres_serwera(argumenty.serwer, dopusc_http_lokalny=True)
            return polecenie_klucz(serwer, argumenty.zapisz_do)
        konf = wczytaj_konfiguracje(argumenty.konfiguracja)
        if argumenty.polecenie == "sprawdz":
            return polecenie_sprawdz(konf)
        if argumenty.polecenie == "inicjalizuj":
            return polecenie_inicjalizuj(konf, argumenty.wymus)
        return polecenie_uruchom(konf, argumenty.raz)
    except (BladKonfiguracji, BladStanu, BladSieci, RuntimeError, OSError, ValueError) as blad:
        log.error("%s", blad)
        return 2


if __name__ == "__main__":
    sys.exit(main())
