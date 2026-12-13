# Polka X3 and X4 beta source

Polka.patch applies to CrossPoint e204e68605eb474e82049ec7a923ffcfd1b2f378 with FreeInk SDK ebbd3f59a2d3488bc64797193b599ef754ec8fe1. Both MIT notices are included. The HTTPS trust anchor is ISRG Root X2 from the Mozilla CA store. Recheck the upstream chain before each release.

From the directory containing the patch use a clean checkout with Git, Python 3 and PlatformIO. Follow upstream prerequisites. Keep the SDK at the pinned revision.

```sh
git clone --no-checkout https://github.com/crosspoint-reader/crosspoint-reader.git c3
git -C c3 checkout --detach e204e68605eb474e82049ec7a923ffcfd1b2f378
git -C c3 submodule update --init freeink-sdk
git -C c3 apply --check ../Polka.patch
git -C c3 apply ../Polka.patch
python3 test-c3.py
pio run -d c3 -e gh_release
clang++ -std=c++20 -fsanitize=address,undefined -Ic3 test-summary.cpp -o test-summary
./test-summary
python3 test-log.py
```

The host test uses clang++ with ASan and UBSan, stub radio, clock and server. The SD application image is c3/.pio/build/gh_release/firmware.bin. Use the ordinary application image only. Check the ESP32-C3 header, checksum, SHA-256 trailer and size against the 0x640000 OTA partition. Version suffixes distinguish the fork. Build timestamps may differ.

The release used PioArduino 55.03.311, Arduino 3.3.11, ESP-IDF 5.5.5 and SCons 4.11.1. If the build environment replaces tool-scons in place and fails to load FortranCommon, point SCONS_LIB_DIR at the extracted scons-local-4.11.1 directory for that run. Do not change project dependencies.
