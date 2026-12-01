#include <Arduino.h>
#include <Wire.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>
#include <HX711.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_VL53L1X.h>
#include "secrets.h"

// ============================================================
// 1. Wi-Fi & Server Configuration
// ============================================================
const char* WIFI_SSID  = SECRET_WIFI_SSID;
const char* WIFI_PASS  = SECRET_WIFI_PASS;
const char* SERVER_URL = SECRET_SERVER_URL;

// ============================================================
// 2. Hardware Pin Mapping (NodeMCU v2)
// ============================================================
#define PIN_HX711_DT      D5  // GPIO 14
#define PIN_HX711_SCK     D6  // GPIO 12
#define PIN_I2C_SDA       D2  // GPIO 4 (Shared: OLED 0x3C + VL53L1X 0x29)
#define PIN_I2C_SCL       D1  // GPIO 5 (Shared: OLED 0x3C + VL53L1X 0x29)
#define PIN_BTN_REFILL    D3  // GPIO 0 (Active-LOW, internal/board pull-up)
#define PIN_LED_WARN      D7  // GPIO 13 (Active-HIGH RED warning LED via 330 ohm)
#define PIN_LED_PRESENCE  D0  // GPIO 16 (Onboard blue LED, active-LOW)

// ============================================================
// 3. Calibration, Thresholds & Timing Constants
// ============================================================
const float   CALIBRATION_FACTOR    = -213.00f; // Locked-in EK6015 calibration
const float   BOWL_TARE_OFFSET_G    = 0.0f;     // Set to bowl weight if not taring with bowl on boot
const long EMPTY_BOWL_RAW_OFFSET = -94352L;

const int16_t DETECT_DIST_MM        = 300;      // Pet presence threshold (30 cm)
const uint8_t PRESENCE_CONFIRM_HITS = 3;        // Consecutive readings to confirm presence

const float   EMPTY_THRESHOLD_G     = 10.0f;    // Bowl considered EMPTY at or below 10 g
const float   EMPTY_HYSTERESIS_G    = 3.0f;     // Clears EMPTY warning at >= 13 g (prevents flicker)
const float   MIN_ATE_G             = 2.0f;     // Minimum weight drop to count as ATE (filters noise)

const unsigned long INACTIVITY_TIMEOUT_MS = 5000;  // 5 s without presence ends session
const unsigned long SETTLE_DELAY_MS       = 1500;  // Wait 1.5 s for scale to settle after pet leaves
const unsigned long BTN_DEBOUNCE_MS       = 50;    // Switch debounce window
const unsigned long REFILL_COOLDOWN_MS    = 3000;  // Ignore hand presence right after refill press
const unsigned long WIFI_RETRY_MS         = 10000; // Non-blocking Wi-Fi reconnect interval

// ============================================================
// 4. Hardware Objects & System State
// ============================================================
HX711 scale;
Adafruit_SSD1306 display(128, 64, &Wire, -1);
Adafruit_VL53L1X vl53;

bool oledOk = false;
bool tofOk  = false;

// Tracked food state
float trackedFoodWeightG = 0.0f;  // Last verified stable food weight
float lastAteG           = 0.0f;  // Grams consumed in most recent ATE event
bool  isBowlEmpty        = true;  // Warning LED state (with hysteresis)

// Display operation state
enum LastOp { OP_READY, OP_REFILL, OP_ATE, OP_NO_FOOD };
LastOp lastOperation = OP_NO_FOOD;

// Eating session state machine
bool          sessionActive     = false;
unsigned long sessionStartMs    = 0;
unsigned long lastPresenceMs    = 0;
float         sessionStartWeightG = 0.0f;
unsigned long refillCooldownUntil = 0;
unsigned long lastIdleWeightCheckMs = 0;
const unsigned long IDLE_WEIGHT_SYNC_MS = 2000; // Sync unattributed weight changes every 2 s while idle

// Presence debounce state
int16_t lastDistMm     = -1;
uint8_t presenceHits   = 0;
bool    petPresent     = false;

// Button & Wi-Fi timers
bool          lastBtnReading     = HIGH;
bool          stableBtnState     = HIGH;
unsigned long lastBtnChangeMs    = 0;
unsigned long lastWifiAttemptMs  = 0;

// ============================================================
// 5. Modular Core Functions
// ============================================================

// Non-blocking Wi-Fi check and reconnect
void check_wifi() {
  if (WiFi.status() == WL_CONNECTED) return;

  unsigned long now = millis();
  if (now - lastWifiAttemptMs >= WIFI_RETRY_MS) {
    lastWifiAttemptMs = now;
    Serial.println("[WiFi] Reconnecting...");
    WiFi.begin(WIFI_SSID, WIFI_PASS);
  }
}

// Read outlier-rejected food weight in grams (excluding bowl)
float read_weight(uint8_t samples = 9) {
  if (!scale.wait_ready_timeout(500)) {
    Serial.println("[WARN] HX711 not ready");
    return trackedFoodWeightG;
  }

  if (samples < 5) samples = 5;
  if (samples > 15) samples = 15;

  long raw[15];
  for (uint8_t i = 0; i < samples; i++) {
    raw[i] = scale.read();
    yield(); // Keep ESP8266 Wi-Fi stack happy between 10 Hz conversions
  }

  // Insertion sort to isolate outliers
  for (uint8_t i = 1; i < samples; i++) {
    long key = raw[i];
    int8_t j = i - 1;
    while (j >= 0 && raw[j] > key) {
      raw[j + 1] = raw[j];
      j--;
    }
    raw[j + 1] = key;
  }

  // Drop the lowest 2 and highest 2 samples, average the middle core
  uint8_t trim = 2;
  long sum = 0;
  uint8_t count = samples - (2 * trim);
  for (uint8_t i = trim; i < samples - trim; i++) {
    sum += raw[i];
  }

  float avgRaw = (float)sum / (float)count;
  float w = ((avgRaw - (float)EMPTY_BOWL_RAW_OFFSET) / CALIBRATION_FACTOR) - BOWL_TARE_OFFSET_G;

  // Deadband: snap tiny drift within +/- 0.4 g to zero or current tracked weight
  if (fabsf(w) < 0.4f) return 0.0f;
  if (fabsf(w - trackedFoodWeightG) < 0.4f) return trackedFoodWeightG;
  return w;
}

// Wait for consecutive readings to settle within +/-0.8 g (used for REFILL and session end)
float read_stable_weight() {
  float prev = read_weight(5);
  for (uint8_t attempt = 0; attempt < 8; attempt++) {
    delay(200);
    yield();
    float curr = read_weight(5);
    if (fabsf(curr - prev) <= 0.8f) {
      return max(0.0f, (curr + prev) * 0.5f);
    }
    prev = curr;
  }
  return max(0.0f, prev);
}

// Read VL53L1X proximity sensor with consecutive-hit filtering against noise
bool read_presence() {
  if (!tofOk) {
    digitalWrite(PIN_LED_PRESENCE, HIGH); // Onboard LED OFF
    return false;
  }

  if (vl53.dataReady()) {
    lastDistMm = vl53.distance(); // Returns -1 when out of range
    vl53.clearInterrupt();

    bool rawHit = (lastDistMm > 0 && lastDistMm < DETECT_DIST_MM);
    if (rawHit) {
      if (presenceHits < PRESENCE_CONFIRM_HITS) presenceHits++;
    } else {
      presenceHits = 0;
    }
    petPresent = (presenceHits >= PRESENCE_CONFIRM_HITS);
    digitalWrite(PIN_LED_PRESENCE, petPresent ? LOW : HIGH); // Active-LOW onboard LED
  }
  return petPresent;
}

// Update OLED with the most recent operation: REFILL, ATE (with grams), or NO FOOD
void update_oled() {
  if (!oledOk) return;

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  // Top bar: Wi-Fi & live food weight
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print(WiFi.status() == WL_CONNECTED ? "WiFi:OK" : "WiFi:--");
  display.setCursor(62, 0);
  display.print("Bowl:");
  display.print(trackedFoodWeightG, 0);
  display.print("g");
  display.drawLine(0, 10, 127, 10, SSD1306_WHITE);

  // Main operation status
  display.setCursor(0, 18);
  display.setTextSize(2);

  if (isBowlEmpty || lastOperation == OP_NO_FOOD) {
    display.println("NO FOOD");
    display.setTextSize(1);
    display.setCursor(0, 44);
    display.print("Refill & press button");
  } else if (lastOperation == OP_REFILL) {
    display.println("REFILL");
    display.setTextSize(1);
    display.setCursor(0, 44);
    display.print("Loaded: ");
    display.print(trackedFoodWeightG, 1);
    display.print(" g");
  } else if (lastOperation == OP_ATE) {
    display.println("ATE");
    display.setTextSize(1);
    display.setCursor(0, 44);
    display.print("Consumed: ");
    display.print(lastAteG, 1);
    display.print(" g");
  } else {
    display.println("READY");
    display.setTextSize(1);
    display.setCursor(0, 44);
    display.print(sessionActive ? "Pet detected..." : "Waiting for pet");
  }

  display.display();
}

// Transmit <duration_s, ATE_g, code> to Hostinger PHP endpoint
bool send_record(int durationSec, float ateG, int code) {
  check_wifi();
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[HTTP] Skipped transmit: Wi-Fi disconnected");
    return false;
  }

  BearSSL::WiFiClientSecure client;
  client.setInsecure(); // Skip root CA pinning for Hostinger HTTPS

  HTTPClient http;
  String url = String(SERVER_URL) +
               "?duration_s=" + String(durationSec) +
               "&ATE_g="      + String(ateG, 2) +
               "&code="       + String(code);

  Serial.print("[HTTP] GET ");
  Serial.println(url);

  if (!http.begin(client, url)) {
    Serial.println("[HTTP] Unable to connect");
    return false;
  }

  int httpCode = http.GET();
  if (httpCode > 0) {
    String payload = http.getString();
    Serial.printf("[HTTP] %d -> %s\n", httpCode, payload.c_str());
  } else {
    Serial.printf("[HTTP] Error: %s\n", http.errorToString(httpCode).c_str());
  }

  http.end();
  return (httpCode == HTTP_CODE_OK);
}

// Control RED warning LED on D0 with hysteresis to prevent flickering
void check_warning() {
  bool prevEmpty = isBowlEmpty;

  if (!isBowlEmpty && trackedFoodWeightG <= EMPTY_THRESHOLD_G) {
    isBowlEmpty = true;
  } else if (isBowlEmpty && trackedFoodWeightG >= (EMPTY_THRESHOLD_G + EMPTY_HYSTERESIS_G)) {
    isBowlEmpty = false;
  }

  digitalWrite(PIN_LED_WARN, isBowlEmpty ? HIGH : LOW);

  if (isBowlEmpty != prevEmpty) {
    if (isBowlEmpty) {
      lastOperation = OP_NO_FOOD;
      Serial.println("[WARN] Bowl EMPTY -> RED LED ON");
    } else {
      Serial.println("[WARN] Food available -> RED LED OFF");
    }
    update_oled();
  }
}

// Handle debounced Refill pushbutton (D3). REFILL occurs ONLY here.
void handle_refill() {
  bool reading = digitalRead(PIN_BTN_REFILL);

  if (reading != lastBtnReading) {
    lastBtnChangeMs = millis();
    lastBtnReading = reading;
  }

  if ((millis() - lastBtnChangeMs) > BTN_DEBOUNCE_MS) {
    if (reading != stableBtnState) {
      stableBtnState = reading;

      // Trigger once on falling edge (button pressed)
      if (stableBtnState == LOW) {
        Serial.println("[REFILL] Button pressed -> measuring stable weight...");

        // Cancel any in-progress session triggered by user's hand pouring food
        sessionActive = false;

        // Wait for button release so holding the button cannot fire duplicates
        while (digitalRead(PIN_BTN_REFILL) == LOW) {
          delay(10);
          yield();
        }
        stableBtnState = HIGH;
        lastBtnReading = HIGH;

        delay(400); // Brief pause for kibble/bowl to stop moving
        float newWeightG = read_stable_weight();
        trackedFoodWeightG = newWeightG;

        lastOperation = OP_REFILL;
        check_warning();
        update_oled();

        Serial.printf("[REFILL] Recorded: <-1, %.2f, -1>\n", newWeightG);
        send_record(-1, newWeightG, -1);

        // Cooldown so pulling your hand away doesn't immediately start an eating session
        refillCooldownUntil = millis() + REFILL_COOLDOWN_MS;
      }
    }
  }
}

// Detect eating sessions using VL53L1X presence + fresh pre/post weight
void detect_session() {
  unsigned long now = millis();
  if (now < refillCooldownUntil) return;

  bool present = read_presence();

  if (!sessionActive) {
    // Session Start: pet first detected near the bowl
    if (present) {
      sessionActive       = true;
      sessionStartMs      = now;
      lastPresenceMs      = now;
      // Measure actual weight right when presence begins (prevents stale-weight bugs)
      sessionStartWeightG = max(0.0f, read_weight(5));
      trackedFoodWeightG  = sessionStartWeightG;
      Serial.printf("[SESSION] Started (fresh start weight: %.2f g)\n", sessionStartWeightG);
    } else if (now - lastIdleWeightCheckMs >= IDLE_WEIGHT_SYNC_MS) {
      // Idle Sync: if food was removed/added while no pet was present, keep tracked weight & LED accurate
      lastIdleWeightCheckMs = now;
      float w1 = read_weight(3);
      float w2 = read_weight(3);
      if (fabsf(w1 - w2) <= 0.8f) { // Only update when scale is completely still
        float cleanW = max(0.0f, (w1 + w2) * 0.5f);
        if (fabsf(cleanW - trackedFoodWeightG) >= 1.5f) {
          trackedFoodWeightG = cleanW;
          check_warning();
          update_oled();
          Serial.printf("[IDLE] Synced unattributed weight change -> %.2f g\n", trackedFoodWeightG);
        }
      }
    }
  } else {
    // Pet still present -> refresh inactivity timer
    if (present) {
      lastPresenceMs = now;
      return;
    }

    // Session End: no presence for INACTIVITY_TIMEOUT_MS
    if ((now - lastPresenceMs) >= INACTIVITY_TIMEOUT_MS) {
      sessionActive = false;

      // Let bowl vibrations settle before taking final weight
      delay(SETTLE_DELAY_MS);
      float endWeightG = read_stable_weight();
      float eatenG     = sessionStartWeightG - endWeightG;

      // Update tracked weight to actual remaining food regardless of whether pet ate
      trackedFoodWeightG = endWeightG;

      int durationSec = (int)((lastPresenceMs - sessionStartMs) / 1000UL);
      if (durationSec < 1) durationSec = 1;

      if (eatenG >= MIN_ATE_G) {
        // ATE Event (+1)
        lastAteG      = eatenG;
        lastOperation = OP_ATE;

        Serial.printf("[SESSION] ATE: <%d, %.2f, 1> (remaining: %.2f g)\n",
                      durationSec, eatenG, trackedFoodWeightG);

        check_warning();
        update_oled();
        send_record(durationSec, eatenG, 1);
      } else {
        // NO EATING Event (presence without food weight decrease)
        Serial.printf("[SESSION] NO EATING (start: %.2f g, end: %.2f g, delta: %.2f g)\n",
                      sessionStartWeightG, endWeightG, eatenG);
        check_warning();
        update_oled();
      }
    }
  }
}

// ============================================================
// 6. Setup & Main Loop
// ============================================================
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\n=== Smart Pet Feeder Boot ===");

  pinMode(PIN_BTN_REFILL, INPUT_PULLUP);
  pinMode(PIN_LED_WARN, OUTPUT);
  digitalWrite(PIN_LED_WARN, LOW);       // External red LED OFF
  pinMode(PIN_LED_PRESENCE, OUTPUT);
  digitalWrite(PIN_LED_PRESENCE, HIGH);  // Onboard blue LED OFF (active-LOW)

  // Shared I2C Bus
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);

  // OLED Init
  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    oledOk = true;
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 20);
    display.println("Booting & Taring...");
    display.println("Keep bowl empty");
    display.display();
  } else {
    Serial.println("[ERR] OLED not found at 0x3C");
  }

  // VL53L1X Init
  if (vl53.begin(0x29, &Wire) && vl53.startRanging()) {
    vl53.setTimingBudget(50);
    tofOk = true;
    Serial.println("[OK] VL53L1X ready at 0x29");
  } else {
    Serial.println("[ERR] VL53L1X init failed");
  }

  // HX711 Init using fixed calibration & fixed empty-bowl offset
  scale.begin(PIN_HX711_DT, PIN_HX711_SCK);
  if (scale.wait_ready_timeout(1500)) {
    scale.set_scale(CALIBRATION_FACTOR);
    scale.set_offset(EMPTY_BOWL_RAW_OFFSET);
    trackedFoodWeightG = read_stable_weight();
    Serial.printf("[OK] HX711 ready (initial food weight: %.2f g)\n", trackedFoodWeightG);
  } else {
    Serial.println("[ERR] HX711 timeout");
  }

  // Connect Wi-Fi
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - wifiStart) < 10000) {
    delay(250);
    yield();
    Serial.print(".");
  }
  Serial.println(WiFi.status() == WL_CONNECTED ? "\n[OK] Wi-Fi connected" : "\n[WARN] Wi-Fi offline (will retry)");

  // Initialize warning LED and OLED
  isBowlEmpty = (trackedFoodWeightG <= EMPTY_THRESHOLD_G);
  digitalWrite(PIN_LED_WARN, isBowlEmpty ? HIGH : LOW);
  lastOperation = isBowlEmpty ? OP_NO_FOOD : OP_READY;
  update_oled();
}

void loop() {
  check_wifi();
  handle_refill();
  detect_session();
  check_warning();
  delay(50);
}
