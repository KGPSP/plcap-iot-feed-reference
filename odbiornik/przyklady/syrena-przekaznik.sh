#!/bin/sh
# Program wyjścia dla odbiornika IoT Feed (wyjscie.typ = "polecenie").
#
# SZABLON - NIE SPRAWDZONY NA SPRZĘCIE. Działanie potwierdza dopiero próba IOT-11
# na rzeczywistym torze syreny (instrukcja, rozdz. 8), uzgodniona według § 7 ust. 4
# porozumienia, bo powoduje emisję dźwięku.
#
# Kontrakt z odbiornikiem:
#   syrena-przekaznik start   - zlecenie alarmu modulowanego 3 min
#   syrena-przekaznik stop    - koniec sygnału / stan bezpieczny (wywoływane po 180 s,
#                               przy starcie i przy zatrzymaniu usługi)
#   kod wyjścia 0 = sukces, inny = błąd (odbiornik zapisze "blad_sterowania")
#   zmienne: IOT_COMMAND_ID, IOT_SIGNAL_CODE (dla stop pusta)
#
# Przykład dla Raspberry Pi OS (Bookworm) z przekaźnikiem na GPIO17, narzędzie pinctrl.
# Wariant "podtrzymanie": przekaźnik zwiera wejście programu sterownika syreny przez
# cały czas sygnału. Dla wejścia impulsowego (np. program 3 min uruchamiany impulsem)
# w gałęzi start daj impuls (dh; sleep 1; dl), a gałąź stop pozostaw jako dl.
#
# Sprzętowy ogranicznik czasu w sterowniku syreny jest wymagany niezależnie od tego
# skryptu: odbiornik może ulec awarii w trakcie sygnału.
set -eu
PIN=17

case "${1:-}" in
  start)
    logger -t syrena-przekaznik "START komenda=${IOT_COMMAND_ID:-?} sygnal=${IOT_SIGNAL_CODE:-?}"
    pinctrl set "$PIN" op dh
    ;;
  stop)
    pinctrl set "$PIN" op dl
    logger -t syrena-przekaznik "STOP komenda=${IOT_COMMAND_ID:-?}"
    ;;
  *)
    echo "użycie: $0 start|stop" >&2
    exit 2
    ;;
esac
