# microlink branch

Remote flashing over Tailscale: the YD-ESP32S3 DAP board joins the
tailnet itself (MicroLink, a Tailscale-compatible ESP-IDF component),
so CMSIS-DAP (port 3240) and TCP2UART (port 1234) are reachable from
any tailnet node without port forwarding or a subnet router.

Verified 2026-12-12: flashed `deploy/Template.bin` (7,236 bytes) to an
M2L31KIDAE at APROM 0x0 from a cloud VM through the board, erase +
program + verify in ~130 s over a Hong Kong DERP relay (~235 ms RTT).
TCP2UART received the target's `Hello World` output.

## Layout

- `firmware/` — wireless-esp8266-dap firmware with MicroLink integrated
  - `components/microlink/` — MicroLink 2.3.0 plus local fixes:
    - ESP-IDF v6.1 crash fix: do not call `netif_set_up()` /
      `netif_set_link_up()` / `netif_set_link_down()` on the WireGuard
      netif; IDF v6.1's esp_netif status callback dereferences
      `netif->state` as an `esp_netif_t` and crashes. Set flags directly
      (`src/ml_wg_mgr.c`, `components/wireguard_lwip/src/wireguardif.c`).
    - `-Wno-error=stringop-truncation` for -O2 builds (CMakeLists.txt).
  - `main/main.c` — starts MicroLink after `wifi_init()`
    (device name `daplink-s3`, DERP region 20 = Hong Kong, empty auth
    key: node keys persist in NVS after first interactive login).
  - `main/CMakeLists.txt` — modern `idf_component_register`
    (IDF v6.1 legacy `register_component()` ignores include dirs).
  - `sdkconfig.defaults.esp32s3` — PSRAM (octal 80 MHz), lwIP socket
    count, mbedTLS ChaCha20-Poly1305, MicroLink config, 16 MB flash.
  - `main/wifi_configuration.h` — placeholder credentials in this
    repo; fill in your SSID/password before building.
- `tools/pyocd/` — host side
  - `elaphurelink_pyocd.py` — pyOCD transport over elaphureLink vendor
    async scope (length-prefixed framing, pipelining-safe).
  - `flash_target.py` — flash a .bin with the official CMSIS pack
    flash algorithm via pyOCD FileProgrammer.
- `deploy/Template.bin` — M2L31 template program (prints Hello World).
- `.github/workflows/deploy-template.yml` — GitHub Actions deploy:
  runner joins the tailnet, flashes Template.bin to the M2L31.
  Needs repository secret `TS_AUTHKEY`.
- `.github/workflows/build-firmware.yml` — builds `firmware/` with
  ESP-IDF v6.1.1, uploads flash images. Flash only the app at
  `0x10000` to preserve NVS (Tailscale authorization).

## Flash manually

```sh
pip install pyocd==0.47.0
curl -LO https://raw.githubusercontent.com/OpenNuvoton/cmsis-packs/master/Nuvoton_DFP/Nuvoton.NuMicroM23_DFP.1.0.10.pack
cd tools/pyocd
python flash_target.py ../../deploy/Template.bin \
  --target m2l31kidae --pack ../../Nuvoton.NuMicroM23_DFP.1.0.10.pack \
  --host 100.100.67.5 --base 0x0
```

probe-rs note: stock probe-rs CLI (0.32) has no CMSIS-DAP-over-TCP
transport, which is why this uses pyOCD.
