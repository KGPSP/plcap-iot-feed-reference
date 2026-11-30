#!/bin/sh
# Koniec do końca: stanowisko testowe (Python, ../odbiornik/stanowisko_testowe.py) -> odbiornik C
# -> nadzorca cyklu -> plik LINE OUT. Bez publikowania alarmu w systemie. Wymaga python3 + cryptography.
set -eu
TU=$(cd "$(dirname "$0")/.." && pwd)
BIN="$TU/odbiornik-iot-feed"
LAB="$TU/../odbiornik/stanowisko_testowe.py"
T=$(mktemp -d)
PORT=${PORT:-0}
trap 'kill $SERWER 2>/dev/null || true; rm -rf "$T"' EXIT

blad() { echo "E2E BŁĄD: $*" >&2; exit 1; }

# 1. Sygnał testowy 2 s (PCM16 mono) i manifest pakietu.
python3 -I - "$T" <<'EOF'
import hashlib, json, math, struct, sys, wave
k = sys.argv[1]
with wave.open(k + "/alarm.wav", "wb") as w:
    w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000)
    faza = 0.0; ramki = bytearray()
    for i in range(16000):
        f = 625 + 275 * math.sin(2 * math.pi * i / 8000 / 5 - math.pi / 2)
        faza += 2 * math.pi * f / 8000
        ramki += struct.pack("<h", int(round(0.8 * math.sin(faza) * 32767)))
    w.writeframes(bytes(ramki))
d = open(k + "/alarm.wav", "rb").read()
wpis = {"plik": "alarm.wav", "sha256": hashlib.sha256(d).hexdigest(), "rozmiar": len(d),
        "format": "pcm16", "fs": 8000, "kanaly": 1, "czas_ms": 2000}
json.dump({"wersja": "e2e-1", "funkcje": {"ALARM": wpis, "ODWOLANIE": wpis}}, open(k + "/manifest.json", "w"))
EOF

# 2. Stanowisko: START dla 2061011 opublikowany 3 s po starcie serwera.
python3 "$LAB" --katalog "$T/lab" --port "$PORT" --terc 2061011 --scenariusz start --opoznienie-s 3 > "$T/serwer.log" 2>&1 &
SERWER=$!
for _ in 1 2 3 4 5 6 7 8 9 10; do [ -f "$T/lab/konfiguracja-lab.json" ] && break; sleep 0.3; done
sleep 0.5

# 3. Konfiguracja stanowiska + wyjście audio do pliku, PTT jako program zapisujący dziennik.
python3 -I - "$T" <<'EOF'
import json, sys
k = sys.argv[1]
d = json.load(open(k + "/lab/konfiguracja-lab.json"))
d["tryb"] = "wykonanie"
d["wyjscie"] = {"typ": "audio", "pakiet": k + "/manifest.json",
                "audio": {"backend": "plik", "urzadzenie": k + "/lineout.raw", "kanaly": 2, "kanal": "lewy", "tempo_rzeczywiste": 1},
                "ptt": {"typ": "polecenie", "wlacz": ["/bin/sh", "-c", "echo ON $IOT_COMMAND_ID >> " + k + "/ptt.log"],
                        "wylacz": ["/bin/sh", "-c", "echo OFF $IOT_COMMAND_ID >> " + k + "/ptt.log"]},
                "tpre_ms": 300, "tpost_ms": 300, "tolerancja_ms": 1000}
json.dump(d, open(k + "/lab/konfiguracja-lab.json", "w"))
EOF
K="$T/lab/konfiguracja-lab.json"

"$BIN" sprawdz -k "$K" > "$T/sprawdz.log" 2>&1 || { cat "$T/sprawdz.log"; blad "sprawdz"; }
"$BIN" inicjalizuj -k "$K" > /dev/null 2>&1 || blad "inicjalizuj"
# Publikacja po 3 s zostaje widoczna najpóźniej w następnym przedziale 5 s.
sleep 8
"$BIN" uruchom --raz -k "$K" > "$T/uruchom1.log" 2>&1 || blad "uruchom 1"
grep -q "zdarzenie=START_CYKLU" "$T/uruchom1.log" || { cat "$T/uruchom1.log"; blad "brak START_CYKLU"; }
sleep 4 # Tpre + 2 s audio + Tpost; nadzorca pracuje dalej po zakończeniu procesu odbiornika
"$BIN" uruchom --raz -k "$K" > "$T/uruchom2.log" 2>&1 || blad "uruchom 2"
grep -q "zdarzenie=WYNIK_CYKLU .*wynik=wykonany_w_calosci" "$T/uruchom2.log" || { cat "$T/uruchom2.log"; blad "brak wyniku"; }
grep -c "START_CYKLU" "$T/uruchom2.log" | grep -q '^0$' || blad "druga emisja tej samej komendy"
[ "$(sed 's/ .*//' "$T/ptt.log" | tr '\n' ' ')" = "OFF ON OFF OFF " ] || { cat "$T/ptt.log"; blad "sekwencja PTT"; }
python3 -I - "$T" <<'EOF' || blad "LINE OUT"
import struct, sys, wave
k = sys.argv[1]
z = wave.open(k + "/alarm.wav").readframes(16000)
o = open(k + "/lineout.raw", "rb").read()
lewy = b"".join(o[i:i + 2] for i in range(0, len(o), 4))
prawy = b"".join(o[i + 2:i + 4] for i in range(0, len(o), 4))
assert len(o) == 16000 * 4, len(o)
assert lewy == z, "kanał lewy różny od pliku"
assert prawy == b"\0" * len(prawy), "kanał prawy nie jest cichy"
print("LINE OUT: 16000 ramek zgodnych z plikiem, prawy kanał cichy")
EOF
echo "E2E OK: stanowisko -> odbiornik C -> PTT ON -> Tpre -> audio 2 s -> Tpost -> PTT OFF; jedna emisja"
