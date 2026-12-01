// Local HTTP API for Home Assistant and other LAN clients.
// hudsonbrendon/NerdMiner_v2 feat/local-api
//
//   GET  /api/system/info     -> live stats + config (JSON)
//   PATCH /api/system         -> {"wallet","pool_url","pool_port","pool_password","timezone","save_stats"} saves + restarts
//   POST /api/system/restart
//   POST /api/system/reset    -> wipes WiFi + config, reboots into the NerdMinerAP portal
//   POST /api/display         -> {"on": bool} and/or {"next_screen": true}
//   POST /api/system/OTA      -> multipart firmware upload (app image), reboots on success
//
// ponytail: no auth, same trust model as AxeOS/Bitaxe on the LAN. Add a token if the miner ever leaves the LAN.

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <ArduinoJson.h>
#include <esp_system.h>

#include "localApi.h"
#include "version.h"
#include "monitor.h"
#include "drivers/storage/storage.h"
#include "drivers/storage/nvMemory.h"
#include "drivers/displays/display.h"
#include "drivers/devices/device.h"
#ifdef T_DISPLAY
#include <TFT_eSPI.h>  // defines TFT_BL (backlight pin); needs device.h first
#endif
#ifndef TFT_BL
#warning "TFT_BL undefined: display_on will always report true"
#endif

extern TSettings Settings;
extern nvMemory nvMem;
extern monitor_data mMonitor;
extern uint32_t templates, hashes, Mhashes, totalKHashes;
extern volatile uint32_t shares, valids;
extern double best_diff;
extern volatile double g_pool_difficulty;
extern volatile uint32_t g_accepted, g_rejected;
extern volatile double g_best_hash_diff;
extern volatile uint32_t g_candidates;
bool mining_pool_connected();
bool mining_subscribed();
void reset_configuration();

static WebServer server(80);
static bool started = false;
static bool otaOk = false;

// Hashrate sampler: delta of the hash counter over the last ~5 s.
static uint64_t lastHashes = 0;
static uint32_t lastSampleMs = 0;
static double hashrateKhs = 0;

static uint64_t totalHashesNow() { return (uint64_t)Mhashes * 1000000ULL + hashes; }

static void sampleHashrate() {
  uint32_t now = millis();
  if (now - lastSampleMs < 5000) return;
  uint64_t h = totalHashesNow();
  if (lastSampleMs && h >= lastHashes)
    hashrateKhs = (double)(h - lastHashes) / (double)(now - lastSampleMs);  // H/ms == kH/s
  lastHashes = h;
  lastSampleMs = now;
}

static const char *resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt_watchdog";
    case ESP_RST_TASK_WDT: return "task_watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_EXT: return "external";
    default: return "unknown";
  }
}

static bool displayOn() {
#ifdef TFT_BL
  return digitalRead(TFT_BL);
#else
  return true;
#endif
}

static void sendJson(JsonDocument &doc, int code = 200) {
  String out;
  serializeJson(doc, out);
  server.send(code, "application/json", out);
}

static void sendOk() { server.send(200, "application/json", "{\"ok\":true}"); }

static void handleInfo() {
  DynamicJsonDocument doc(2048);
  doc["version"] = CURRENT_VERSION;
  doc["api_version"] = LOCAL_API_VERSION;
#ifdef NERDMINERV2
  doc["board"] = "NerdminerV2";
#else
  doc["board"] = "unknown";
#endif
  doc["chip"] = ESP.getChipModel();
  doc["mac"] = WiFi.macAddress();
  doc["hostname"] = WiFi.getHostname();
  doc["ip"] = WiFi.localIP().toString();
  doc["ssid"] = WiFi.SSID();
  doc["rssi"] = WiFi.RSSI();
  doc["uptime_s"] = (uint32_t)(millis() / 1000);
  doc["reset_reason"] = resetReason();
  doc["free_heap"] = ESP.getFreeHeap();
  doc["temperature_c"] = temperatureRead();
  // Upstream never sets NM_hashing on T-Display boards, so derive it from the stratum session.
  const char *state = "waiting_config";
  if (mining_subscribed() && hashrateKhs > 0) state = "hashing";
  else if (mMonitor.NerdStatus != NM_waitingConfig) state = "connecting";
  doc["state"] = state;
  doc["hashrate_khs"] = hashrateKhs;
  doc["total_hashes"] = totalHashesNow();
  doc["templates"] = templates;
  doc["shares_32bit"] = shares;
  doc["blocks_found"] = valids;
  doc["best_difficulty"] = best_diff;
  doc["best_hash_difficulty"] = g_best_hash_diff;
  doc["candidates_16bit"] = g_candidates;
  doc["accepted"] = g_accepted;
  doc["rejected"] = g_rejected;
  doc["pool_difficulty"] = g_pool_difficulty;
  doc["pool_connected"] = mining_pool_connected();
  doc["pool_subscribed"] = mining_subscribed();
  doc["display_on"] = displayOn();
  doc["screen"] = currentDisplayDriver->current_cyclic_screen;
  doc["screens"] = currentDisplayDriver->num_cyclic_screens;
  JsonObject cfg = doc.createNestedObject("config");
  cfg["wallet"] = Settings.BtcWallet;
  cfg["pool_url"] = Settings.PoolAddress;
  cfg["pool_port"] = Settings.PoolPort;
  cfg["pool_password"] = Settings.PoolPassword;
  cfg["timezone"] = Settings.Timezone;
  cfg["save_stats"] = Settings.saveStats;
  sendJson(doc);
}

static void handlePatch() {
  DynamicJsonDocument body(1024);
  if (deserializeJson(body, server.arg("plain"))) {
    server.send(400, "application/json", "{\"error\":\"invalid json\"}");
    return;
  }
  if (body.containsKey("wallet")) {
    const char *w = body["wallet"];
    if (!w || strlen(w) < 14 || strlen(w) >= sizeof(Settings.BtcWallet)) {
      server.send(400, "application/json", "{\"error\":\"invalid wallet\"}");
      return;
    }
    strncpy(Settings.BtcWallet, w, sizeof(Settings.BtcWallet) - 1);
  }
  if (body.containsKey("pool_url")) Settings.PoolAddress = body["pool_url"].as<String>();
  if (body.containsKey("pool_port")) Settings.PoolPort = body["pool_port"].as<int>();
  if (body.containsKey("pool_password")) strncpy(Settings.PoolPassword, body["pool_password"] | "x", sizeof(Settings.PoolPassword) - 1);
  if (body.containsKey("timezone")) Settings.Timezone = body["timezone"].as<int>();
  if (body.containsKey("save_stats")) Settings.saveStats = body["save_stats"].as<bool>();
  if (!nvMem.saveConfig(&Settings)) {
    server.send(500, "application/json", "{\"error\":\"save failed\"}");
    return;
  }
  sendOk();
  delay(500);
  ESP.restart();
}

static void handleRestart() {
  sendOk();
  delay(500);
  ESP.restart();
}

static void handleReset() {
  sendOk();
  delay(500);
  reset_configuration();  // wipes WiFi + stats and restarts into the portal
}

static void handleDisplay() {
  DynamicJsonDocument body(256);
  deserializeJson(body, server.arg("plain"));
  if (body.containsKey("on") && body["on"].as<bool>() != displayOn()) alternateScreenState();
  if (body["next_screen"] | false) switchToNextScreen();
  sendOk();
}

static void handleOtaDone() {
  server.send(otaOk ? 200 : 500, "application/json", otaOk ? "{\"ok\":true}" : "{\"error\":\"update failed\"}");
  if (otaOk) {
    delay(1000);
    ESP.restart();
  }
}

static void handleOtaUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaOk = false;
    Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    Update.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    otaOk = Update.end(true);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
  }
}

void localApiLoop() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!started) {
    String host = "nerdminer-" + WiFi.macAddress().substring(9);
    host.replace(":", "");
    host.toLowerCase();
    if (MDNS.begin(host.c_str())) {
      MDNS.addService("nerdminer", "tcp", 80);
      MDNS.addServiceTxt("nerdminer", "tcp", "version", CURRENT_VERSION);
      MDNS.addServiceTxt("nerdminer", "tcp", "mac", WiFi.macAddress());
      MDNS.addService("http", "tcp", 80);
    }
    server.on("/api/system/info", HTTP_GET, handleInfo);
    server.on("/api/system", HTTP_PATCH, handlePatch);
    server.on("/api/system/restart", HTTP_POST, handleRestart);
    server.on("/api/system/reset", HTTP_POST, handleReset);
    server.on("/api/display", HTTP_POST, handleDisplay);
    server.on("/api/system/OTA", HTTP_POST, handleOtaDone, handleOtaUpload);
    server.begin();
    started = true;
  }
  sampleHashrate();
  server.handleClient();
}
