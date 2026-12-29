// =====================================================================
// 芭樂園智慧綠光驅蛾裝置｜完整程式 v1
// 開發板：Raspberry Pi Pico W（Earle Philhower arduino-pico 核心）
// 函式庫：Adafruit NeoPixel、DHT sensor library、Adafruit Unified Sensor、U8g2
//        （USE_WIFI = 1 時另需 PubSubClient）
//
// 功能：
//   1. 日落時間：用 NOAA 公式依經緯度與日期計算日出、日落
//   2. 開關燈：過日落 + 光照連續 5 分鐘偏暗 → 開燈；
//             光照連續 5 分鐘回升，或接近日出 → 關燈（開、關門檻不同，防閃爍）
//   3. 自我校正：記錄每天「實際天暗 − 日落」，用最近 3 天平均預測隔天天暗時刻
//   4. 故障備援：環境光感測器異常 → 改用「日落 + 校正值」開燈、日出前關燈
//      開燈 10 秒後檢查燈旁光敏電阻，沒變亮就回報燈具異常
//   5. 土壤濕度連動：讀值超過門檻判定缺水，送出事件（Node-RED 儀表板跳出通知）
//   6. 手動控制：序列埠或 MQTT 指令 on / off / auto
//
// 序列埠輸出（可直接複製成簡報的測試數據）：
//   DAY,日期,日出,日落          每天一行
//   EVENT,時間,類型,原因         開關燈、故障、缺水等事件
//   CALIB,日期,日落,實際天暗,差值,預測,誤差   自我校正紀錄
//   DATA,時間,環境光,燈旁光,土壤,溫度,濕度,燈,模式   定時紀錄
//
// 模擬模式（SIM_MODE 1，Wokwi 用）：
//   時間從 2026-12-19 15:00 開始，以 SPEED 倍速前進（預設 1 秒 = 5 分鐘，
//   3 天約 15 分鐘跑完）。環境光用「虛擬天色」產生，每天天暗時間略有不同。
//   序列埠可輸入指令：
//     on / off / auto   手動開燈、關燈、回到自動
//     f                 模擬環境光感測器故障（再輸入一次恢復）
//     l                 模擬燈具故障（開燈後燈旁光不會變亮）
// =====================================================================

#include <Wire.h>
#include <U8g2lib.h>
#include <Adafruit_NeoPixel.h>
#include <DHT.h>
#include <math.h>

// ===== 模式設定 =====
#define SIM_MODE   1         // 1 = Wokwi 模擬；0 = 實體裝置
#define USE_WIFI   1         // 1 = 連 Wi-Fi + MQTT（傳資料給 Node-RED）；0 = 不連網
#define LOG        Serial1   // Wokwi 用 Serial1；實體接電腦看請改成 Serial
#define DHT_TYPE   DHT22     // Wokwi 用 DHT22；實體請改成 DHT11

#if USE_WIFI
#include <WiFi.h>
#include <PubSubClient.h>
#if SIM_MODE
const char* WIFI_SSID    = "Wokwi-GUEST";    // Wokwi 模擬用的虛擬 Wi-Fi，不用密碼
const char* WIFI_PASS    = "";
#else
const char* WIFI_SSID    = "請填WiFi名稱";   // 實體裝置：填你們手機熱點或宿舍 Wi-Fi
const char* WIFI_PASS    = "請填WiFi密碼";
#endif
const char* MQTT_HOST    = "broker.hivemq.com";
const char* TOPIC_PREFIX = "guava7/";        // 換成你們自己的，避免跟別組撞到
WiFiClient net;
PubSubClient mqtt(net);
#endif

// ===== 腳位 =====
#define PIN_LIGHT_ENV   A0   // GP26 環境光
#define PIN_LIGHT_LAMP  A1   // GP27 燈旁光
#define PIN_SOIL        A2   // GP28 土壤濕度
#define PIN_DHT         16
#define PIN_RING        18
#define PIN_RELAY       20
#define RING_COUNT      12

// ===== 參數 =====
const float LAT = 22.646;    // 屏科大
const float LON = 120.605;
const int   DARK_ON    = 800;   // 光敏電阻越暗讀值越高：高於 800 → 夠暗
const int   BRIGHT_OFF = 650;   // 低於 650 → 變亮（中間留緩衝防閃爍）
const long  HOLD_S     = 5 * 60;  // 連續 5 分鐘才切換
const int   SOIL_DRY   = 900;   // 土壤讀值越高越乾：高於 900 → 缺水
const int   SOIL_OK    = 850;   // 低於 850 → 解除缺水
const int   DEFAULT_OFFSET = 15; // 還沒有校正資料時，假設日落後 15 分鐘天暗

#if SIM_MODE
const long SPEED = 300;       // 模擬倍速：1 秒 = 300 秒（5 分鐘）
#endif

typedef long long tsec;       // 「台灣時間」的秒數（從 1970-01-01 起算）

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
Adafruit_NeoPixel ring(RING_COUNT, PIN_RING, NEO_GRB + NEO_KHZ800);
DHT dht(PIN_DHT, DHT_TYPE);

// ===== 狀態 =====
bool  lampOn = false;
bool  manual = false;          // 手動模式
bool  envFault = false;        // 環境光感測器異常 → 備援模式
bool  soilDry = false;
bool  timeValid = false;
tsec  darkSince = 0, brightSince = 0;
long  curDay = -1, startDay = -1;
int   sunriseMin = 0, sunsetMin = 0;
bool  calibratedToday = false;
int   offsets[3]; int offsetCount = 0, offsetPos = 0;
unsigned long lampOnAtMs = 0; bool lampChecked = true; int lampRefOff = 0;
unsigned long envBadSinceMs = 0, envGoodSinceMs = 0;
float temperature = NAN, humidity = NAN;
unsigned long lastDhtMs = 0, lastRingMs = 0, lastPubMs = 0;
tsec  lastDataPrint = 0;
int   envLight = 0, lampLight = 0, soil = 0;
#if SIM_MODE
unsigned long t0Ms = 0;
bool  simEnvFault = false, simLampBroken = false;
#endif

void publishSun();

// ---------- 日期工具 ----------
long daysFromCivil(int y, int m, int d) {
  y -= m <= 2;
  long era = (y >= 0 ? y : y - 399) / 400;
  long yoe = y - era * 400;
  long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}
void civilFromDays(long z, int &y, int &m, int &d) {
  z += 719468;
  long era = (z >= 0 ? z : z - 146096) / 146097;
  long doe = z - era * 146097;
  long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  y = yoe + era * 400;
  long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  long mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y += (m <= 2);
}
String fmtTime(tsec t) {          // 2026-12-19 17:35
  int y, m, d; civilFromDays(t / 86400, y, m, d);
  long s = t % 86400;
  char b[20]; snprintf(b, sizeof(b), "%04d-%02d-%02d %02ld:%02ld", y, m, d, s / 3600, (s / 60) % 60);
  return String(b);
}
String fmtDate(long day) {
  int y, m, d; civilFromDays(day, y, m, d);
  char b[12]; snprintf(b, sizeof(b), "%04d-%02d-%02d", y, m, d);
  return String(b);
}
String fmtMin(int mins) {         // 17:35
  char b[8]; snprintf(b, sizeof(b), "%02d:%02d", mins / 60, mins % 60);
  return String(b);
}

// ---------- 日出日落（NOAA 公式）----------
void calcSun(long day, int &riseMin, int &setMin) {
  int y, m, d; civilFromDays(day, y, m, d);
  int doy = day - daysFromCivil(y, 1, 1) + 1;
  float g = 2 * PI / 365.0 * (doy - 1);
  float eq = 229.18 * (0.000075 + 0.001868 * cos(g) - 0.032077 * sin(g)
                       - 0.014615 * cos(2 * g) - 0.040849 * sin(2 * g));
  float decl = 0.006918 - 0.399912 * cos(g) + 0.070257 * sin(g) - 0.006758 * cos(2 * g)
               + 0.000907 * sin(2 * g) - 0.002697 * cos(3 * g) + 0.00148 * sin(3 * g);
  float lat = LAT * DEG_TO_RAD;
  float ha = acos(cos(90.833 * DEG_TO_RAD) / (cos(lat) * cos(decl)) - tan(lat) * tan(decl)) * RAD_TO_DEG;
  riseMin = lround(720 - 4 * (LON + ha) - eq + 480);   // +480 = UTC+8
  setMin  = lround(720 - 4 * (LON - ha) - eq + 480);
}

// ---------- 時間 ----------
tsec nowLocal() {
#if SIM_MODE
  const tsec SIM_START = (tsec)daysFromCivil(2026, 12, 19) * 86400 + 15 * 3600;
  return SIM_START + (tsec)(millis() - t0Ms) * SPEED / 1000;
#else
  time_t t = time(nullptr);
  timeValid = t > 1700000000;
  return (tsec)t + 8 * 3600;
#endif
}

// ---------- 自我校正 ----------
int avgOffset() {
  if (offsetCount == 0) return DEFAULT_OFFSET;
  long s = 0; for (int i = 0; i < offsetCount; i++) s += offsets[i];
  return lround((float)s / offsetCount);
}
void recordCalibration(tsec darkStart) {
  if (calibratedToday) return;
  int darkMin = (darkStart % 86400) / 60;
  int offset = darkMin - sunsetMin;
  if (offset < -30 || offset > 90) return;       // 不合理（例如白天被遮住）就不採用
  int pred = sunsetMin + avgOffset();
  LOG.println("CALIB," + fmtDate(curDay) + ",日落=" + fmtMin(sunsetMin) + ",實際天暗=" + fmtMin(darkMin)
              + ",差值=" + String(offset) + "分,預測=" + fmtMin(pred) + ",誤差=" + String(darkMin - pred) + "分");
  offsets[offsetPos] = offset; offsetPos = (offsetPos + 1) % 3;
  if (offsetCount < 3) offsetCount++;
  calibratedToday = true;
}

// ---------- 事件與輸出 ----------
void publish(const char* sub, const String& payload) {
#if USE_WIFI
  if (mqtt.connected()) mqtt.publish((String(TOPIC_PREFIX) + sub).c_str(), payload.c_str());
#endif
}
void logEvent(const char* type, const String& reason, tsec now) {
  LOG.println("EVENT," + fmtTime(now) + "," + type + "," + reason);
  publish("event", "{\"time\":\"" + fmtTime(now) + "\",\"type\":\"" + type + "\",\"reason\":\"" + reason + "\"}");
}

// ---------- 燈 ----------
void showRing(bool on) {
  for (int i = 0; i < RING_COUNT; i++) ring.setPixelColor(i, on ? ring.Color(0, 150, 0) : 0);
  ring.show();
}
void setLamp(bool on, const String& reason, tsec now) {
  if (on == lampOn) return;
  if (on) lampRefOff = lampLight;              // 記下開燈前燈旁的讀值
  lampOn = on;
  digitalWrite(PIN_RELAY, on ? HIGH : LOW);
  if (on) delay(100);                          // 等繼電器吸合、燈環通電
  showRing(on);
  if (on) { lampOnAtMs = millis(); lampChecked = false; }
  logEvent(on ? "ON" : "OFF", reason, now);
}

// ===== 開關燈判斷 =====
void updateLamp(int light, bool afterSunset, bool nearSunrise, tsec now) {
  if (!lampOn) {                                   // 白天｜等待
    if (afterSunset && !nearSunrise && light > DARK_ON) {
      if (darkSince == 0) darkSince = now;         // 開始變暗的時刻 = 實際天暗
      if (now - darkSince >= HOLD_S) {
        setLamp(true, "日落後光照偏暗5分鐘", now);
        recordCalibration(darkSince);
        darkSince = 0;
      }
    } else darkSince = 0;
  } else {                                         // 夜晚｜開燈
    if (nearSunrise) { setLamp(false, "接近日出", now); return; }
    if (light < BRIGHT_OFF) {
      if (brightSince == 0) brightSince = now;
      if (now - brightSince >= HOLD_S) {
        setLamp(false, "光照回升5分鐘", now);
        brightSince = 0;
      }
    } else brightSince = 0;
  }
}

// ===== 故障備援：用「日落 + 校正值」開燈、日出前關燈 =====
void backupLamp(int mod, tsec now) {
  int predOn = sunsetMin + avgOffset();
  bool shouldOn = (mod >= predOn) || (mod < sunriseMin - 10);
  if (shouldOn && !lampOn) setLamp(true, "備援：到達預測天暗時刻" + fmtMin(predOn), now);
  if (!shouldOn && lampOn) setLamp(false, "備援：接近日出", now);
}

void checkEnvSensor(int raw, tsec now) {
#if SIM_MODE
  bool bad = simEnvFault;
  (void)raw;
  if (bad != envFault) {
#else
  bool bad = raw < 5 || raw > 1018;                // 斷線或短路
  unsigned long ms = millis();
  if (bad) { envGoodSinceMs = 0; if (!envBadSinceMs) envBadSinceMs = ms; }
  else     { envBadSinceMs = 0;  if (!envGoodSinceMs) envGoodSinceMs = ms; }
  bool change = envFault ? (envGoodSinceMs && ms - envGoodSinceMs > 30000)
                         : (envBadSinceMs && ms - envBadSinceMs > 30000);
  if (change) {
#endif
    envFault = !envFault;
    darkSince = brightSince = 0;
    if (envFault) logEvent("FAULT", "環境光感測器異常，改用預測時刻開關燈", now);
    else          logEvent("RECOVER", "環境光感測器恢復，回到自動模式", now);
  }
}

void checkLamp(tsec now) {
  if (!lampOn || lampChecked || millis() - lampOnAtMs < 10000) return;
  lampChecked = true;
  if (lampRefOff < 500) return;                    // 開燈前周圍還很亮（白天），比不出差別，不檢查
  if (lampLight > lampRefOff - 100) logEvent("LAMP_FAULT", "開燈後燈旁光沒有變亮，請檢查燈具", now);
}

void checkSoil(tsec now) {
  if (!soilDry && soil > SOIL_DRY) { soilDry = true;  logEvent("SOIL_DRY", "土壤讀值" + String(soil) + "，請澆水", now); }
  if (soilDry && soil < SOIL_OK)   { soilDry = false; logEvent("SOIL_OK", "土壤讀值" + String(soil) + "，已恢復", now); }
}

// ===== 模擬用：虛擬天色 =====
#if SIM_MODE
int simLight(float mod) {
  int dayIdx = curDay - startDay;
  int delayMin = 12 + (int)((curDay * 7919L) % 9);   // 每天日落後 12~20 分鐘天暗（模擬雲量不同）
  float v;
  if (mod >= 720) v = 800 + 18.75 * (mod - (sunsetMin + delayMin));   // 傍晚逐漸變暗
  else            v = 650 - 18.75 * (mod - (sunriseMin - 15));        // 清晨逐漸變亮
  if (dayIdx == 1 && mod >= 21 * 60 && mod < 21 * 60 + 2) v = 300;    // 第 2 晚 21:00 車燈照到 2 分鐘
  v += random(-10, 11);
  return constrain((int)v, 200, 950);
}
#endif

// ===== 指令 =====
void handleCommand(String c, tsec now) {
  c.trim(); c.toLowerCase();
  if (c == "on")        { manual = true;  setLamp(true,  "手動開燈", now); }
  else if (c == "off")  { manual = true;  setLamp(false, "手動關燈", now); }
  else if (c == "auto") { manual = false; darkSince = brightSince = 0; logEvent("AUTO", "回到自動模式", now); }
#if SIM_MODE
  else if (c == "f")    { simEnvFault = !simEnvFault; }
  else if (c == "l")    { simLampBroken = !simLampBroken; LOG.println(simLampBroken ? "# 模擬燈具故障" : "# 燈具恢復"); }
#endif
}

#if USE_WIFI
void onMqtt(char* topic, byte* payload, unsigned int len) {
  String s; for (unsigned int i = 0; i < len; i++) s += (char)payload[i];
  handleCommand(s, nowLocal());
}
void netLoop() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!mqtt.connected()) {
    static unsigned long lastTry = 0;
    if (millis() - lastTry < 5000) return;
    lastTry = millis();
    if (mqtt.connect(("guava-" + String(random(10000))).c_str())) {
      mqtt.subscribe((String(TOPIC_PREFIX) + "cmd").c_str());
      LOG.println("# MQTT 已連線");
      if (curDay >= 0) publishSun();
    }
  }
  mqtt.loop();
}
#endif

void publishSun() {
  publish("sun", "{\"date\":\"" + fmtDate(curDay) + "\",\"sunrise\":\"" + fmtMin(sunriseMin)
                  + "\",\"sunset\":\"" + fmtMin(sunsetMin) + "\"}");
}

// ===== 每天換日 =====
void updateDay(tsec now) {
  long day = now / 86400;
  if (day == curDay) return;
  curDay = day;
  if (startDay < 0) startDay = day;
  calcSun(day, sunriseMin, sunsetMin);
  calibratedToday = false;
  LOG.println("DAY," + fmtDate(day) + ",日出=" + fmtMin(sunriseMin) + ",日落=" + fmtMin(sunsetMin)
              + ",預測天暗=" + fmtMin(sunsetMin + avgOffset()));
  publishSun();
}

void setup() {
  LOG.begin(115200);
  pinMode(PIN_RELAY, OUTPUT);
  digitalWrite(PIN_RELAY, LOW);
  Wire.setSDA(8); Wire.setSCL(9);
  oled.begin();
  ring.begin(); ring.setBrightness(80); ring.show();
  dht.begin();
  randomSeed(analogRead(PIN_SOIL));

#if USE_WIFI
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 15000) delay(200);
  if (WiFi.status() == WL_CONNECTED) {
    LOG.println("# Wi-Fi 已連線");
#if !SIM_MODE
    NTP.begin("time.stdtime.gov.tw", "pool.ntp.org");
    NTP.waitSet(10000);
#endif
    mqtt.setServer(MQTT_HOST, 1883);
    mqtt.setCallback(onMqtt);
  } else {
    LOG.println("# Wi-Fi 連不上，先離線執行");
  }
#endif

#if SIM_MODE
  timeValid = true;
  t0Ms = millis();
  LOG.println("# 模擬模式：1 秒 = " + String(SPEED / 60) + " 分鐘。指令：on / off / auto / f / l");
#endif
}

void loop() {
  tsec now = nowLocal();
  if (timeValid) updateDay(now);
  float mod = (now % 86400) / 60.0;                // 今天的第幾分鐘

  int envRaw = analogRead(PIN_LIGHT_ENV);
#if SIM_MODE
  envLight  = simLight(mod);
  lampLight = (lampOn && !simLampBroken) ? min(envLight, 350) : envLight;   // Wokwi 的燈環照不到光敏電阻，用計算代替
#else
  envLight  = envRaw;
  lampLight = analogRead(PIN_LIGHT_LAMP);
#endif
  soil = analogRead(PIN_SOIL);

  while (LOG.available()) handleCommand(LOG.readStringUntil('\n'), now);
#if USE_WIFI
  netLoop();
#endif

  checkEnvSensor(envRaw, now);
  bool afterSunset = !timeValid || mod >= sunsetMin || mod < sunriseMin;
  bool nearSunrise = timeValid && mod >= sunriseMin - 10 && mod < sunriseMin + 120;

  if (!manual) {
    if (envFault && timeValid) backupLamp((int)mod, now);
    else                       updateLamp(envLight, afterSunset, nearSunrise, now);
  }
  checkLamp(now);
  checkSoil(now);

  if (millis() - lastDhtMs > 2000) {               // DHT 每 2 秒讀一次
    lastDhtMs = millis();
    float t = dht.readTemperature(), h = dht.readHumidity();
    if (!isnan(t) && !isnan(h)) { temperature = t; humidity = h; }
  }
  if (lampOn && millis() - lastRingMs > 1000) { lastRingMs = millis(); showRing(true); }

  const char* mode = manual ? "MAN" : (envFault ? "BAK" : "AUTO");

#if SIM_MODE
  const tsec DATA_EVERY = 30 * 60;                 // 模擬：每 30 分鐘記一筆
#else
  const tsec DATA_EVERY = 10;                      // 實體：每 10 秒記一筆
#endif
  if (now - lastDataPrint >= DATA_EVERY) {
    lastDataPrint = now;
    LOG.println("DATA," + fmtTime(now) + "," + envLight + "," + lampLight + "," + soil + ","
                + String(temperature, 1) + "," + String(humidity, 0) + "," + (lampOn ? "ON" : "OFF") + "," + mode);
  }
#if USE_WIFI
  if (millis() - lastPubMs > 3000) {             // 每 3 秒傳一筆給 Node-RED
    lastPubMs = millis();
    publish("sensor", "{\"time\":\"" + fmtTime(now) + "\",\"light\":" + envLight + ",\"lamp_light\":" + lampLight
                      + ",\"soil\":" + soil + ",\"temp\":" + String(temperature, 1) + ",\"hum\":" + String(humidity, 0)
                      + ",\"lamp\":" + (lampOn ? "true" : "false") + ",\"mode\":\"" + mode + "\"}");
  }
#endif

  // OLED
  oled.clearBuffer();
  oled.setFont(u8g2_font_6x12_tf);
  char line[32];
  String ts = fmtTime(now).substring(5);           // 12-19 17:35
  snprintf(line, sizeof(line), "%s %s", ts.c_str(), mode);                            oled.drawStr(0, 12, line);
  snprintf(line, sizeof(line), "Light %d  Lamp %s", envLight, lampOn ? "ON" : "OFF"); oled.drawStr(0, 24, line);
  snprintf(line, sizeof(line), "Soil %d %s", soil, soilDry ? "DRY!" : "OK");          oled.drawStr(0, 36, line);
  snprintf(line, sizeof(line), "T %.1fC  H %.0f%%", temperature, humidity);           oled.drawStr(0, 48, line);
  snprintf(line, sizeof(line), "Sunset %s +%dm", fmtMin(sunsetMin).c_str(), avgOffset()); oled.drawStr(0, 60, line);
  oled.sendBuffer();

  delay(100);
}
