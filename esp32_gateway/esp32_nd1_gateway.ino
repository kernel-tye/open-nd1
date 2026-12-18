/*
 * OpenND1 ESP32 BLE-to-WiFi Gateway (for "DaHaiVision-ND1")
 * ---------------------------------------------------------
 * Hardware: Any ESP32 / ESP32-C3 / ESP32-S3 (Arduino-ESP32 core)
 * Function:
 *   1. Auto-scans & connects to BLE device "DaHaiVision-ND1"
 *   2. Auto-subscribes to JieLi BLE UART Notify characteristic
 *   3. Parses 1Hz CSV: ND1,<usvh>,<cpm>,<cnt>,<bat_mv>,<trng_hex>
 *   4. Hosts LAN Web Dashboard (http://<ip>/) + /api/telemetry JSON
 */
#include <WiFi.h>
#include <WebServer.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEClient.h>

// ====== WiFi Config (Edit before flashing!) ======
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASS = "YOUR_WIFI_PASSWORD";
const char* TARGET_BLE_NAME = "DaHaiVision-ND1";

WebServer server(80);

struct Nd1Data {
  float usvh = 0.0f;
  uint32_t cpm = 0;
  uint32_t cnt = 0;
  uint32_t bat_mv = 0;
  String trng_hex = "0000000000000000";
  uint32_t last_rx_ms = 0;
  bool ble_connected = false;
} g_nd1;

static BLEAdvertisedDevice* g_foundDev = nullptr;
static bool g_doConnect = false;
static String g_rxLine;

void parseNd1Line(const String& line) {
  if (!line.startsWith("ND1,")) return;
  int p1 = line.indexOf(',', 4);
  int p2 = line.indexOf(',', p1 + 1);
  int p3 = line.indexOf(',', p2 + 1);
  int p4 = line.indexOf(',', p3 + 1);
  if (p1 < 0 || p2 < 0 || p3 < 0 || p4 < 0) return;
  g_nd1.usvh     = line.substring(4, p1).toFloat();
  g_nd1.cpm      = line.substring(p1 + 1, p2).toInt();
  g_nd1.cnt      = line.substring(p2 + 1, p3).toInt();
  g_nd1.bat_mv   = line.substring(p3 + 1, p4).toInt();
  g_nd1.trng_hex = line.substring(p4 + 1);
  g_nd1.trng_hex.trim();
  g_nd1.last_rx_ms = millis();
  Serial.printf("[ND1] %.2f uSv/h | %lu CPM | %lu mV | TRNG=%s\n",
                g_nd1.usvh, g_nd1.cpm, g_nd1.bat_mv, g_nd1.trng_hex.c_str());
}

static void notifyCallback(BLERemoteCharacteristic* chr, uint8_t* data, size_t len, bool isNotify) {
  (void)chr; (void)isNotify;
  for (size_t i = 0; i < len; i++) {
    char c = (char)data[i];
    if (c == '\n' || c == '\r') {
      if (g_rxLine.length() > 0) {
        parseNd1Line(g_rxLine);
        g_rxLine = "";
      }
    } else if (g_rxLine.length() < 120) {
      g_rxLine += c;
    }
  }
}

class MyClientCallback : public BLEClientCallbacks {
  void onConnect(BLEClient* c) override { (void)c; g_nd1.ble_connected = true; }
  void onDisconnect(BLEClient* c) override {
    (void)c;
    g_nd1.ble_connected = false;
    Serial.println("[BLE] Disconnected, will rescan...");
  }
};

class MyScanCallback : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice dev) override {
    if (dev.haveName() && dev.getName() == TARGET_BLE_NAME) {
      Serial.printf("[BLE] Found %s (%s)\n", dev.getName().c_str(), dev.getAddress().toString().c_str());
      BLEDevice::getScan()->stop();
      g_foundDev = new BLEAdvertisedDevice(dev);
      g_doConnect = true;
    }
  }
};

bool connectToND1() {
  BLEClient* client = BLEDevice::createClient();
  client->setClientCallbacks(new MyClientCallback());
  if (!client->connect(g_foundDev)) return false;
  Serial.println("[BLE] Connected! Subscribing to all Notify characteristics...");
  auto* services = client->getServices();
  for (auto& kv : *services) {
    auto* chars = kv.second->getCharacteristics();
    for (auto& ck : *chars) {
      if (ck.second->canNotify()) {
        ck.second->registerForNotify(notifyCallback);
        Serial.printf("  Subscribed: %s\n", ck.first.c_str());
      }
    }
  }
  return true;
}

const char INDEX_HTML[] PROGMEM = R"HTML(
<!DOCTYPE html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>DaHaiVision-ND1 LAN Monitor</title>
<style>body{background:#080d14;color:#e6edf3;font-family:system-ui;text-align:center;padding:24px}
.card{background:#101926;border:1px solid #22344d;border-radius:14px;padding:20px;max-width:420px;margin:14px auto}
.big{font-size:52px;font-weight:800;color:#00e676}.sub{color:#7d8fa8;font-size:14px;margin-top:6px}</style></head>
<body><h2 style="color:#00e5ff">DaHaiVision-ND1 局域网辐射网关</h2>
<div class="card"><div class="big" id="u">--.--</div><div class="sub">μSv/h · <b id="c">0</b> CPM · 总计 <b id="n">0</b></div></div>
<div class="card"><div style="font-size:22px;color:#ffb300" id="b">-.-- V</div><div class="sub" id="t">TRNG: ----------------</div><div class="sub" id="s">连接中...</div></div>
<script>setInterval(async()=>{const d=await(await fetch('/api/telemetry')).json();
u.textContent=d.usvh.toFixed(2);u.style.color=d.usvh>=0.5?'#ff5252':(d.usvh>=0.3?'#ffb300':'#00e676');
c.textContent=d.cpm;n.textContent=d.cnt;b.textContent=(d.bat_mv/1000).toFixed(2)+' V';
t.textContent='TRNG: '+d.trng_hex;s.textContent=d.ble?'BLE 已连接 (DaHaiVision-ND1)':'BLE 扫描中...';},1000);</script></body></html>
)HTML";

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("[WiFi] Connecting");
  while (WiFi.status() != WL_CONNECTED) { delay(400); Serial.print("."); }
  Serial.printf("\n[WiFi] Ready! Open http://%s/\n", WiFi.localIP().toString().c_str());

  server.on("/", []() { server.send_P(200, "text/html", INDEX_HTML); });
  server.on("/api/telemetry", []() {
    String j = "{\"ble\":" + String(g_nd1.ble_connected ? "true" : "false") +
               ",\"usvh\":" + String(g_nd1.usvh, 2) +
               ",\"cpm\":" + String(g_nd1.cpm) +
               ",\"cnt\":" + String(g_nd1.cnt) +
               ",\"bat_mv\":" + String(g_nd1.bat_mv) +
               ",\"trng_hex\":\"" + g_nd1.trng_hex + "\"}";
    server.send(200, "application/json", j);
  });
  server.begin();

  BLEDevice::init("ESP32-ND1-GW");
  BLEScan* scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new MyScanCallback());
  scan->setActiveScan(true);
  scan->start(5, false);
}

void loop() {
  server.handleClient();
  if (g_doConnect) {
    g_doConnect = false;
    if (!connectToND1()) Serial.println("[BLE] Connect failed, will retry...");
  }
  static uint32_t lastScan = 0;
  if (!g_nd1.ble_connected && millis() - lastScan > 6000) {
    lastScan = millis();
    BLEDevice::getScan()->start(4, false);
  }
  delay(5);
}
