/*
 * ============================================================
 *  SMART ATTENDANCE SYSTEM — ESP32 Firmware
 *  Hardware: ESP32 + MFRC522 RFID + I2C 16x2 LCD
 *  Cloud:    Firebase Firestore (via HTTPS REST API)
 * ============================================================
 *
 *  WIRING (Your specific pins):
 *  ┌─────────────┬────────────┐
 *  │  RFID RC522 │   ESP32    │
 *  ├─────────────┼────────────┤
 *  │  SDA (SS)   │  GPIO  5   │
 *  │  SCK        │  GPIO 18   │
 *  │  MOSI       │  GPIO 23   │
 *  │  MISO       │  GPIO 19   │
 *  │  RST        │  GPIO  4   │
 *  │  3.3V       │  3.3V      │
 *  │  GND        │  GND       │
 *  └─────────────┴────────────┘
 *
 *  ┌─────────────┬────────────┐
 *  │  I2C LCD    │   ESP32    │
 *  ├─────────────┼────────────┤
 *  │  SDA        │  GPIO 21   │
 *  │  SCL        │  GPIO 22   │
 *  │  VCC        │  5V        │
 *  │  GND        │  GND       │
 *  └─────────────┴────────────┘
 */

#include <SPI.h>
#include <MFRC522.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>

// ============================================================
//  ★  USER CONFIGURATION — EDIT THESE VALUES  ★
// ============================================================

// ① WiFi Credentials
const char* WIFI_SSID     = "Nikhil";
const char* WIFI_PASSWORD = "12345678";

// ② Firebase Project Details
const char* FIREBASE_PROJECT_ID = "esp32-smart-attendance";
const char* FIREBASE_API_KEY    = "AIzaSyA6GBi3ZGypCegxZgwscxrl9HpW8Ekr6eE";

// ③ NTP Time zone offset in seconds (IST = UTC+5:30 = 19800)
const long  GMT_OFFSET_SEC      = 19800;
const int   DAYLIGHT_OFFSET_SEC = 0;

// ============================================================
//  PIN DEFINITIONS
// ============================================================

#define SS_PIN   5
#define RST_PIN  4

// ============================================================
//  OBJECTS
// ============================================================

MFRC522 rfid(SS_PIN, RST_PIN);
LiquidCrystal_I2C lcd(0x27, 16, 2);

// ============================================================
//  GLOBALS
// ============================================================

String lastUID       = "";
unsigned long lastMs = 0;
const unsigned long COOLDOWN_MS = 4000; // 4 seconds cooldown

// Firestore REST base URL
String FIRESTORE_BASE;

// ============================================================
//  SETUP
// ============================================================

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println(F("\n╔══════════════════════════════╗"));
  Serial.println(F("║  Smart Attendance System     ║"));
  Serial.println(F("║  ESP32 + RFID + Firebase     ║"));
  Serial.println(F("╚══════════════════════════════╝"));

  // Build Firestore URL
  FIRESTORE_BASE = "https://firestore.googleapis.com/v1/projects/";
  FIRESTORE_BASE += FIREBASE_PROJECT_ID;
  FIRESTORE_BASE += "/databases/(default)/documents";

  // Init I2C and LCD
  Wire.begin(21, 22);
  lcd.begin(16, 2); // Pass cols and rows parameters to fix compiling error
  lcd.backlight();
  showLCD("Smart Attend", "Starting...");

  // Init SPI and RFID
  SPI.begin();
  rfid.PCD_Init();
  Serial.println(F("[RFID] RC522 initialized"));

  // Connect WiFi
  connectWiFi();

  // Sync NTP time (needed for correct timestamps)
  showLCD("Syncing Time...", "Please wait");
  configTime(GMT_OFFSET_SEC, DAYLIGHT_OFFSET_SEC, "pool.ntp.org", "time.nist.gov");
  struct tm timeinfo;
  int attempts = 0;
  while (!getLocalTime(&timeinfo) && attempts < 20) {
    delay(500);
    Serial.print(F("."));
    attempts++;
  }
  Serial.println(F("\n[TIME] NTP time synced!"));

  showLCD("Scan your", "RFID Card");
  Serial.println(F("\n[READY] Waiting for card scan...\n"));
}

// ============================================================
//  MAIN LOOP
// ============================================================

void loop() {
  // Reconnect WiFi if disconnected
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println(F("[WiFi] Disconnected! Reconnecting..."));
    connectWiFi();
  }

  // Check for new card
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    return;
  }

  // Get UID formatted like "A1 C5 DC 16"
  String uid = getUID();

  // Cooldown check (prevent double scans)
  if (uid == lastUID && (millis() - lastMs) < COOLDOWN_MS) {
    rfid.PICC_HaltA();
    return;
  }
  lastUID = uid;
  lastMs  = millis();

  Serial.println(F("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"));
  Serial.print(F("[SCAN] Card UID: "));
  Serial.println(uid);

  showLCD("Card Detected", "Looking up...");

  // Clean the UID (remove spaces) to look up in Firestore (e.g. "A1C5DC16")
  String cleanUID = uid;
  cleanUID.replace(" ", "");

  // ── Step 1: Fetch student (Checks local list first, then Firestore) ──
  String name, rollNo, department, year;
  bool found = fetchStudent(cleanUID, uid, name, rollNo, department, year);

  if (!found) {
    Serial.println(F("[ACCESS DENIED] Unknown Card"));
    showLCD("INVALID CARD", "Access Denied");
    delay(3000);
    showLCD("Scan your", "RFID Card");
    rfid.PICC_HaltA();
    rfid.PCD_StopCrypto1();
    return;
  }

  Serial.println("[STUDENT] Welcome " + name + " (" + rollNo + ")");

  // ── Step 2: Show Welcome on LCD ───────────────────────
  showLCD("Welcome", name.substring(0, 16));

  // ── Step 3: Log attendance to Firestore ───────────────
  bool ok = logAttendance(cleanUID, name, rollNo, department, year);

  if (ok) {
    Serial.println(F("[ATTENDANCE] Logged successfully!"));
  } else {
    Serial.println(F("[ERROR] Failed to log attendance!"));
  }

  delay(3000);
  showLCD("Scan your", "RFID Card");

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  Serial.println(F("━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━\n"));
}

// ============================================================
//  FUNCTION: Get RFID UID as space-separated HEX string
//  Produces output like "A1 C5 DC 16"
// ============================================================

String getUID() {
  String uid = "";
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (rfid.uid.uidByte[i] < 0x10) {
      uid += "0";
    }
    uid += String(rfid.uid.uidByte[i], HEX);
    if (i < rfid.uid.size - 1) {
      uid += " ";
    }
  }
  uid.toUpperCase();
  return uid;
}

// ============================================================
//  FUNCTION: Fetch student document from Firestore
//            Checks local hardcoded list first, then queries Firestore
// ============================================================

bool fetchStudent(const String& cleanUID, const String& rawUID, String& name, String& rollNo,
                  String& department, String& year) {
  
  // ── LOCAL STUDENT DATA FALLBACK ──
  if (rawUID == "A1 C5 DC 16") {
    Serial.println(F("[LOCAL] Student recognized: NIKHIL"));
    name       = "NIKHIL BAJPAI";
    rollNo     = "2400970400047";       // Change this to Nikhil's actual Roll No
    department = "Mechanical Engineering";   // Change to actual Department
    year       = "3rd Year";
    return true;
  }
  
  //new student 
if (rawUID == "65 75 35 07") {
    Serial.println(F("[LOCAL] Student recognized: NIKHIL"));
    name       = "KAMAL THAKUR";
    rollNo     = "2400970400031";       // Change this to Nikhil's actual Roll No
    department = "Mechanical Engineering";   // Change to actual Department
    year       = "3rd Year";
    return true;
  }

  //New Student ID
  if (rawUID == "AA 73 E5 FC") {
    Serial.println(F("[LOCAL] Student recognized: NIKHIL"));
    name       = "AYUSH SRIVASTAVA";
    rollNo     = "2300970310058";       // Change this to Nikhil's actual Roll No
    department = "Electornics & Communication Engineering";   // Change to actual Department
    year       = "4th Year";
    return true;
  }


  // You can add more local students here if you want:
  /*
  else if (rawUID == "B2 D4 E5 F6") {
    name       = "ANOTHER STUDENT";
    rollNo     = "CS2023002";
    department = "Comp. Science";
    year       = "3rd Year";
    return true;
  }
  */

  // ── FIRESTORE DATABASE LOOKUP ──
  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  String url = FIRESTORE_BASE + "/students/" + cleanUID + "?key=" + FIREBASE_API_KEY;

  Serial.println("[HTTP] GET " + url);
  if (!http.begin(client, url)) {
    return false;
  }

  int code = http.GET();
  Serial.print(F("[HTTP] Response: "));
  Serial.println(code);

  if (code != 200) {
    http.end();
    return false;
  }

  String payload = http.getString();
  http.end();

  DynamicJsonDocument doc(2048);
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    return false;
  }

  JsonObject fields = doc["fields"];
  if (fields.isNull()) return false;

  name       = fields["name"]["stringValue"]       | "";
  rollNo     = fields["rollNo"]["stringValue"]     | "";
  department = fields["department"]["stringValue"] | "";
  year       = fields["year"]["stringValue"]       | "";

  return name.length() > 0;
}

// ============================================================
//  FUNCTION: Write attendance record to Firestore
// ============================================================

bool logAttendance(const String& cleanUID, const String& name,
                   const String& rollNo, const String& department,
                   const String& year) {
  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  String url = FIRESTORE_BASE + "/attendance?key=" + FIREBASE_API_KEY;

  struct tm t;
  if (!getLocalTime(&t)) {
    Serial.println(F("[TIME] Failed to get local time"));
    return false;
  }
  char dateBuf[11], timeBuf[9];
  strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", &t);
  strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &t);

  // Send UID in clean format
  String body = "{\"fields\":{";
  body += "\"studentId\":{\"stringValue\":\"" + cleanUID + "\"},";
  body += "\"name\":{\"stringValue\":\"" + name + "\"},";
  body += "\"rollNo\":{\"stringValue\":\"" + rollNo + "\"},";
  body += "\"department\":{\"stringValue\":\"" + department + "\"},";
  body += "\"year\":{\"stringValue\":\"" + year + "\"},";
  body += "\"date\":{\"stringValue\":\"" + String(dateBuf) + "\"},";
  body += "\"time\":{\"stringValue\":\"" + String(timeBuf) + "\"},";
  body += "\"status\":{\"stringValue\":\"Present\"}";
  body += "}}";

  if (!http.begin(client, url)) return false;

  http.addHeader("Content-Type", "application/json");
  int code = http.POST(body);
  http.end();

  return (code == 200 || code == 201);
}

// ============================================================
//  FUNCTION: Connect to WiFi
// ============================================================

void connectWiFi() {
  showLCD("Connecting WiFi", String(WIFI_SSID).substring(0, 16));
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print(F("[WiFi] Connecting"));

  int tries = 0;
  while (WiFi.status() != WL_CONNECTED && tries < 40) {
    delay(500);
    Serial.print(F("."));
    tries++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(F("\n[WiFi] Connected!"));
    showLCD("WiFi Connected", WiFi.localIP().toString());
    delay(1500);
  } else {
    Serial.println(F("\n[WiFi] FAILED"));
    showLCD("WiFi Failed!", "Check Config");
    delay(3000);
  }
}

// ============================================================
//  FUNCTION: Show text on LCD
// ============================================================

void showLCD(String line1, String line2) {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(line1.substring(0, 16));
  lcd.setCursor(0, 1);
  lcd.print(line2.substring(0, 16));
}