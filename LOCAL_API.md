# NerdMiner LocalAPI (fork)

Stock NerdMiner V2 firmware has no network interface while mining: no HTTP server,
no OTA (the `huge_app` partition table has a single app slot), and configuration only
through the `NerdMinerAP` captive portal. This fork adds a small local API so Home
Assistant ([hass-nerdminer](https://github.com/hudsonbrendon/hass-nerdminer)) and other
LAN tools can read live stats and change settings.

Build env: `NerdminerV2-LocalAPI` (LilyGo T-Display-S3). It uses `default_8MB.csv`
(two OTA slots), so after the first USB flash every update can go over WiFi.

## Endpoints

| Method | Path | Body | Notes |
|---|---|---|---|
| GET | `/api/system/info` | | hashrate (kH/s), temperature, uptime, shares, best difficulty, pool state, WiFi, config |
| PATCH | `/api/system` | `{"wallet","pool_url","pool_port","pool_password","timezone","save_stats"}` (any subset) | saves to flash and restarts |
| POST | `/api/system/restart` | | |
| POST | `/api/system/reset` | | wipes WiFi + config, reboots into the `NerdMinerAP` portal |
| POST | `/api/display` | `{"on": bool}` / `{"next_screen": true}` | backlight / cycle screens |
| POST | `/api/system/OTA` | multipart `firmware` = app image | flashes the other slot and reboots |

mDNS: `nerdminer-xxxxxx.local`, service `_nerdminer._tcp` (TXT `version`, `mac`). Home
Assistant discovers it automatically.

No authentication, same trust model as AxeOS/Bitaxe: keep it on a trusted LAN.

## First flash (USB)

```bash
esptool --chip esp32s3 write-flash 0x0 NerdminerV2-LocalAPI_factory.bin
```

Then configure WiFi/wallet in the `NerdMinerAP` portal (password `MineYourCoins`) as usual.

Optional zero-touch provisioning at build time (never commit these values):

```bash
export NM_PROV_FLAGS='-D PROV_WIFI_SSID=\"MyWifi\" -D PROV_WIFI_PASS=\"secret\" -D PROV_WALLET=\"bc1q...\" -D PROV_POOL_URL=\"public-pool.io\" -D PROV_POOL_PORT=21496 -D PROV_TIMEZONE=-3'
pio run -e NerdminerV2-LocalAPI
```
