#!/bin/sh
# Builds polka-host from src/polka/Polka.cpp. ARDUINOJSON=<path to ArduinoJson/src> when it is
# not in .pio/libdeps (after `pio run` it is found there).
set -e
cd "$(dirname "$0")"
AJ="${ARDUINOJSON:-$(ls -d ../../.pio/libdeps/*/ArduinoJson/src 2>/dev/null | head -1)}"
[ -d "$AJ" ] || { echo "ArduinoJson not found: set ARDUINOJSON"; exit 1; }
mkdir -p out
g++ -std=gnu++2a -O1 -g -Wall -Wextra -Wno-maybe-uninitialized -fsanitize=address,undefined -DPOLKA_HOST_TEST \
  -Istubs -I../../src -I"$AJ" host.cpp ../../src/polka/Polka.cpp ../../src/util/SdIoMutex.cpp -o out/polka-host
echo built out/polka-host
