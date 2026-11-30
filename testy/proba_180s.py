#!/usr/bin/env python3
"""Cztery rzeczywiste cykle 180 s na loopback. Wszystkie adaptery zapisują wyłącznie pliki."""
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from hashlib import sha256
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "odbiornik"))
import stanowisko_testowe as lab

FS = 8000
SEKUND = 180
KODY = {"ALARM": "SIREN_ALARM_MODULATED_3M", "ODWOLANIE": "SIREN_ALL_CLEAR_CONTINUOUS_3M"}


def atrapa(plik, akcja):
    with plik.open("a") as f:
        print(json.dumps([time.monotonic(), akcja, os.environ["IOT_COMMAND_ID"],
                          os.environ.get("IOT_FUNKCJA") or os.environ.get("IOT_SIGNAL_CODE")]), file=f)


def pakiet(katalog):
    funkcje = {}
    for nazwa in KODY:
        # Dwa różne przebiegi laboratoryjne umożliwiają wykrycie zamiany plików.
        hz = 400 if nazwa == "ODWOLANIE" else 600
        sekunda = b"".join(struct.pack("<h", round(4000 * math.sin(2 * math.pi * hz * i / FS))) for i in range(FS))
        plik = katalog / (nazwa + ".wav")
        with wave.open(str(plik), "wb") as wav:
            wav.setparams((1, 2, FS, 0, "NONE", "not compressed"))
            wav.writeframes(sekunda * SEKUND)
        dane = plik.read_bytes()
        funkcje[nazwa] = dict(plik=plik.name, sha256=sha256(dane).hexdigest(), rozmiar=len(dane),
                              format="pcm16", fs=FS, kanaly=1, czas_ms=SEKUND * 1000)
    (katalog / "manifest.json").write_text(json.dumps({"wersja": "laboratorium-180s", "funkcje": funkcje}))


def proba(root, jezyk, funkcja):
    k = root / (jezyk + "-" + funkcja)
    k.mkdir()
    klucz = lab.klucz_laboratoryjny(k)
    profil = "0.2" if funkcja == "ODWOLANIE" else "0.1"
    przypadek = "odwolanie" if funkcja == "ODWOLANIE" else "start"
    # Inicjalizacja odbywa się przed publikacją. Po rozpoczęciu próby najbliższy
    # nowy przedział feedu zawiera polecenie i ma wyższą sekwencję.
    scenariusz = lab.Scenariusz(przypadek, "2061011", datetime.now(timezone.utc), 3600)
    stanowisko = lab.StanowiskoTestowe(klucz, "lab", scenariusz)
    serwer = stanowisko.serwer()
    watek = threading.Thread(target=serwer.serve_forever, daemon=True)
    watek.start()
    cfg = lab.zapisz_konfiguracje_odbiornika(k, klucz, "lab", serwer.server_port, "2061011", "wykonanie", profil)
    config = json.loads(cfg.read_text())
    adapter = [sys.executable, str(Path(__file__).resolve()), "--atrapa", str(k / "adapter.jsonl")]
    if jezyk == "Python":
        program = [sys.executable, str(ROOT / "odbiornik/odbiornik_iot_feed.py")]
        config["wyjscie"] = {"typ": "polecenie", "start": adapter + ["ALARM"], "stop": adapter + ["OFF"]}
        if profil == "0.2":
            config["wyjscie"]["odwolanie"] = adapter + ["ODWOLANIE"]
    else:
        program = [str(ROOT / "odbiornik-c/odbiornik-iot-feed")]
        config["wyjscie"] = {"typ": "audio", "pakiet": str(root / "manifest.json"),
                             "audio": {"backend": "plik", "urzadzenie": str(k / "lineout.raw"),
                                       "kanaly": 1, "tempo_rzeczywiste": 1},
                             "ptt": {"typ": "polecenie", "wlacz": adapter + ["ON"], "wylacz": adapter + ["OFF"]},
                             "tpre_ms": 100, "tpost_ms": 100, "tolerancja_ms": 1000}
    cfg.write_text(json.dumps(config))
    proc = None
    dziennik = k / "usluga.log"
    try:
        with dziennik.open("w") as f:
            for cmd in ("sprawdz", "inicjalizuj"):
                subprocess.run(program + [cmd, "-k", str(cfg)], stdout=f, stderr=f, check=True, timeout=15)
            scenariusz.publikacja = datetime.now(timezone.utc)
            proc = subprocess.Popen(program + ["uruchom", "-k", str(cfg)], stdout=f, stderr=f)
            termin = time.monotonic() + SEKUND + 45
            while time.monotonic() < termin:
                if proc.poll() is not None:
                    raise RuntimeError("usługa zakończyła się przed wynikiem")
                stan = json.loads((k / "stan-lab.json").read_text())
                zakonczone = [cid for cid, wpis in stan["komendy"].items()
                              if isinstance(wpis, dict) and wpis.get("decyzja") in ("zakonczono", "wykonany_w_calosci")]
                if len(zakonczone) == 1:
                    break
                time.sleep(0.25)
            else:
                raise RuntimeError("brak potwierdzenia zakończenia")
            proc.terminate()
            proc.wait(timeout=15)
            subprocess.run(program + ["uruchom", "--raz", "-k", str(cfg)], stdout=f, stderr=f, check=True, timeout=15)
        cid = zakonczone[0]
        wpisy = [json.loads(x) for x in (k / "adapter.jsonl").read_text().splitlines()]
        wyjscie = [w for w in wpisy if w[2] != "-"]
        akcje = [w[1] for w in wyjscie]
        oczekiwana = "ON" if jezyk == "C" else funkcja
        if akcje != [oczekiwana, "OFF"] or any(w[2] != cid for w in wyjscie):
            raise RuntimeError(f"niezgodna sekwencja adaptera {akcje}")
        spodziewany_kod = funkcja if jezyk == "C" else KODY[funkcja]
        if wyjscie[0][3] != spodziewany_kod:
            raise RuntimeError(f"błędny sygnał {wyjscie[0][3]}")
        czas = wyjscie[1][0] - wyjscie[0][0]
        if not SEKUND - 0.25 <= czas <= SEKUND + 2:
            raise RuntimeError(f"czas adaptera poza tolerancją: {czas:.3f} s")
        dowod = ""
        if jezyk == "C":
            pcm = (k / "lineout.raw").read_bytes()
            with wave.open(str(root / (funkcja + ".wav")), "rb") as wav:
                wzorzec = wav.readframes(FS * SEKUND)
            if len(pcm) != 2 * FS * SEKUND or pcm != wzorzec:
                raise RuntimeError(f"niepełny lub niezgodny PCM: {len(pcm) // 2} ramek")
            dowod = f", {len(pcm) // 2} ramek, SHA-256 PCM {sha256(pcm).hexdigest()}"
        return f"{jezyk} {funkcja}: jedna emisja, {czas:.3f} s na atrapie{dowod}, po restarcie 0 powtórek"
    except Exception as exc:
        log = dziennik.read_text()[-6000:] if dziennik.exists() else ""
        raise RuntimeError(f"{jezyk}/{funkcja}: {exc}\n{log}") from exc
    finally:
        if proc and proc.poll() is None:
            proc.terminate()
            proc.wait(timeout=15)
        serwer.shutdown()
        serwer.server_close()
        watek.join()


def main():
    with tempfile.TemporaryDirectory(prefix="plcap-180-") as tmp, ThreadPoolExecutor(max_workers=4) as executor:
        root = Path(tmp)
        pakiet(root)
        zadania = [executor.submit(proba, root, j, f) for j in ("C", "Python") for f in KODY]
        for wynik in zadania:
            print(wynik.result(), flush=True)


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "--atrapa":
        atrapa(Path(sys.argv[2]), sys.argv[3])
    else:
        main()
