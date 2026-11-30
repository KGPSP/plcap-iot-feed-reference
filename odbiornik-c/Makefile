# Odbiornik IoT Feed (wariant A) dla sterownika syreny elektronicznej - C11 + POSIX.
#   make            - program (macOS: OpenSSL z Homebrew; Linux: pakiety systemowe)
#   make ALSA=1     - z wyjściem ALSA (Linux: apt install libasound2-dev)
#   make test       - testy jednostkowe i integracyjne
#   make asan       - testy z AddressSanitizer i UBSan
#   make e2e        - koniec do końca ze stanowiskiem testowym (Python)

CC ?= cc
PYTHON ?= python3
CSTD = -std=c11 -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE -D_XOPEN_SOURCE=700
OSTRZEZENIA = -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wno-format-truncation -Werror
CFLAGS ?= -O2 -g
LDLIBS = -lcurl -lcrypto -lm

UNAME := $(shell uname -s)
ifeq ($(UNAME),Darwin)
OPENSSL ?= $(shell brew --prefix openssl@3 2>/dev/null)
endif
ifneq ($(OPENSSL),)
CPPFLAGS += -I$(OPENSSL)/include
LDFLAGS += -L$(OPENSSL)/lib
endif
ifeq ($(ALSA),1)
CPPFLAGS += -DODB_ALSA
LDLIBS += -lasound
endif

RDZEN = src/json.c src/czas.c src/terc.c src/podpis.c src/wav.c src/pakiet.c src/konfiguracja.c src/stan.c \
        src/ocena.c src/dziennik.c
PLATFORMA = src/kryptografia_openssl.c src/http_curl.c src/proces.c src/audio_plik.c src/audio_alsa.c \
            src/cykl.c src/odbiornik.c
NAGLOWKI = $(wildcard src/*.h)

all: odbiornik-iot-feed

odbiornik-iot-feed: $(RDZEN) $(PLATFORMA) src/main.c $(NAGLOWKI)
	$(CC) $(CSTD) $(OSTRZEZENIA) $(CPPFLAGS) $(CFLAGS) -o $@ $(RDZEN) $(PLATFORMA) src/main.c $(LDFLAGS) $(LDLIBS)

testy/testy: $(RDZEN) $(PLATFORMA) testy/testy.c $(wildcard testy/*.inc) $(NAGLOWKI)
	$(CC) $(CSTD) $(OSTRZEZENIA) -Isrc $(CPPFLAGS) $(CFLAGS) -o $@ $(RDZEN) $(PLATFORMA) testy/testy.c $(LDFLAGS) $(LDLIBS)

test: testy/testy odbiornik-iot-feed
	./testy/testy
	$(PYTHON) testy/inicjalizacja.py

asan:
	$(MAKE) clean
	$(MAKE) test CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"

e2e: odbiornik-iot-feed
	./testy/e2e.sh

e2e-180: odbiornik-iot-feed
	$(PYTHON) ../testy/proba_180s.py

clean:
	rm -rf odbiornik-iot-feed testy/testy *.dSYM testy/*.dSYM

.PHONY: all test asan e2e e2e-180 clean
