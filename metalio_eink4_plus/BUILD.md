# Polka metalio_eink4_plus beta source

Polka.patch applies to CrossPoint ac4b53bf0c11d88a259e849bb05a0d73096ab9f7 with FreeInk SDK 63b438ffe95b1df7b5328d13d52c741e65b48347. Both MIT notices are included. The HTTPS trust anchor is ISRG Root X2 from the Mozilla CA store. Recheck the upstream chain before each release.

From the directory containing the patch use a clean checkout with Git, Python 3 and PlatformIO. Follow upstream prerequisites. Keep the SDK at the pinned revision.

```sh
git clone --no-checkout https://github.com/crosspoint-reader/crosspoint-reader.git c3
git -C c3 fetch origin feat-metalio-eink4plus
git -C c3 checkout --detach ac4b53bf0c11d88a259e849bb05a0d73096ab9f7
git -C c3 submodule update --init freeink-sdk
git -C c3/freeink-sdk submodule update --init libs/display/epdiy
git -C c3 apply --check ../Polka.patch
git -C c3 apply ../Polka.patch
python3 test-c3.py
pio run -d c3 -e metalio_eink4_plus
clang++ -std=c++20 -fsanitize=address,undefined -Ic3 test-summary.cpp -o test-summary
./test-summary
python3 test-log.py
```

The host test uses clang++ with ASan and UBSan, stub radio, clock and server. The SD application image is c3/.pio/build/metalio_eink4_plus/firmware.bin. Use the ordinary application image only. Check the ESP32-S31 header, checksum, SHA-256 trailer and size against the 0x640000 OTA partition. Version suffixes distinguish the fork. Build timestamps may differ.

Use pioarduino PlatformIO Core 6.2, platform 61.04.00-RC1 and the EPDiy submodule 8570fdd2f1ed4b7b712112733183871d62b33ddb. Review freeink-sdk/docs/metalio-eink4-plus-support.md. QIO, display, touch and boot are unverified on hardware.

The signed update is scoped to metalio_eink4_plus. The 88-byte header binds PLK-OTA1, padded board and version fields, little-endian byte count and SHA-256. It is followed by the DER length, P-256 signature and zero padding. Signing is external. Rebuilding alone does not create an OTA release. The signature applies to the Wi-Fi flow only. SD installation uses the existing CrossPoint checks. An interrupted write leaves the previous boot selection in place. A bad boot after successful installation can require manual recovery.

This image statically links EPDiy under LGPL-3.0. See EPDiy-LICENSE.txt, FREEINK-EPDiy.md and the [GPL-3.0](https://www.gnu.org/licenses/gpl-3.0.txt) and [LGPL-3.0](https://www.gnu.org/licenses/lgpl-3.0.txt) texts. The above submodule command checks out its exact source. To relink with modifications, edit the checked out library before building, rebuild and install the local application via SD. Gray8 waveform attribution is in LICENSE.gray8. Use the same ESP-IDF bootloader (6.1.0, 94639ab7251) for the matching S31 application.
