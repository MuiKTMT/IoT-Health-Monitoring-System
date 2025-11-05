#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <MPU6050.h>
#include "MAX30100_PulseOximeter.h"
#include <WiFi.h>
#include <WebSocketsServer.h>
#include <ArduinoJson.h>

// --- Cấu hình WiFi ---
const char* ssid = "lazywolf";
const char* password = "Dat2000@";

// --- Cấu hình ---
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define BUTTON_PIN 9
#define LED_PIN 7
#define REPORTING_PERIOD_MS 1000
#define BATTERY_PIN 3

// --- Thông số người dùng ---
float USER_WEIGHT_KG = 70.0; // Có thể thay đổi từ app
const float STEP_THRESHOLD = 1.2;
const float CALORIES_PER_STEP_KG = 0.00065;

// --- Cấu hình ADC ---
const float ADC_MAX = 4095.0;
const float ADC_REF_VOLT = 3;
const float VOLT_DIVIDER = 2.0;

// --- Khởi tạo cảm biến ---
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
MPU6050 mpu;
PulseOximeter pox;

// --- WebSocket Server ---
WebSocketsServer webSocket = WebSocketsServer(81);

// --- Biến toàn cục ---
volatile bool isRunning = false;
volatile unsigned long lastDebounceTime = 0;
const unsigned long debounceDelay = 200;

int stepCount = 0;
float calorie = 0.0;
long lastStepTime = 0;
float lastAccelMag = 0.0;

float heartRate = 0;
uint8_t spO2 = 0;
float batteryPercent = 0;
float batteryVoltage = 0;
int batteryADC = 0;

uint32_t tsLastReport = 0;
uint32_t lastWebSocketSend = 0;

// --- Biến hẹn giờ ---
unsigned long alarmTimeSeconds = 0; // Thời gian hẹn (giây), 0 = tắt
volatile bool alarmTriggered = false;
volatile bool ledBlinkState = false;
unsigned long lastBlinkTime = 0;
const unsigned long blinkInterval = 500; // Nhấp nháy mỗi 500ms

// --- Biến đồng hồ ---
hw_timer_t * timer = NULL;
volatile unsigned long secondsElapsed = 0;
volatile bool updateDisplayFlag = false;

// --- ISR nút nhấn ---
void IRAM_ATTR toggleRunning() {
  unsigned long now = millis();
  if (now - lastDebounceTime > debounceDelay) {
    if (alarmTriggered) {
      // Nếu đang báo thức, reset lại thông số
      alarmTriggered = false;
      digitalWrite(LED_PIN, LOW);
      
      // Reset thông số
      stepCount = 0;
      calorie = 0.0;
      secondsElapsed = 0;
      heartRate = 0;
      spO2 = 0;
      lastAccelMag = 0.0;
      
    } else {
      isRunning = !isRunning;
      digitalWrite(LED_PIN, isRunning);
      
      if (isRunning) {
        secondsElapsed = 0;
        stepCount = 0;
        calorie = 0.0;
      } else {
        display.clearDisplay();
        display.display();
      }
    }
    lastDebounceTime = now;
  }
}

// --- ISR timer ---
void IRAM_ATTR onTimer() {
  if (isRunning) {
    secondsElapsed++;
    updateDisplayFlag = true;
    
    // Kiểm tra hẹn giờ
    if (alarmTimeSeconds > 0 && secondsElapsed >= alarmTimeSeconds) {
      alarmTriggered = true;
    }
  }
}

// --- Hàm đọc phần trăm pin ---
float readBatteryPercent() {
  batteryADC = analogRead(BATTERY_PIN);
  batteryVoltage = (batteryADC / ADC_MAX) * ADC_REF_VOLT * VOLT_DIVIDER;

  if (batteryVoltage > 4.2) batteryVoltage = 4.2;
  if (batteryVoltage < 3.0) batteryVoltage = 3.0;

  float percent = (batteryVoltage - 3.0) / (4.2 - 3.0) * 100.0;
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;

  return percent;
}

// --- Hàm gửi dữ liệu qua WebSocket ---
void sendDataToClients() {
  StaticJsonDocument<300> doc;
  
  doc["isRunning"] = isRunning;
  doc["steps"] = stepCount;
  doc["calories"] = round(calorie * 10) / 10.0;
  doc["heartRate"] = round(heartRate * 10) / 10.0;
  doc["spO2"] = spO2;
  doc["battery"] = round(batteryPercent);
  doc["voltage"] = round(batteryVoltage * 100) / 100.0;
  doc["time"] = secondsElapsed;
  doc["weight"] = USER_WEIGHT_KG;
  doc["alarmTime"] = alarmTimeSeconds;
  doc["alarmTriggered"] = alarmTriggered;
  
  String jsonString;
  serializeJson(doc, jsonString);
  
  webSocket.broadcastTXT(jsonString);
}

// --- WebSocket Event Handler ---
void webSocketEvent(uint8_t num, WStype_t type, uint8_t * payload, size_t length) {
  switch(type) {
    case WStype_DISCONNECTED:
      Serial.printf("[%u] Disconnected!\n", num);
      break;
      
    case WStype_CONNECTED:
      {
        IPAddress ip = webSocket.remoteIP(num);
        Serial.printf("[%u] Connected from %d.%d.%d.%d\n", num, ip[0], ip[1], ip[2], ip[3]);
        sendDataToClients();
      }
      break;
      
    case WStype_TEXT:
      {
        Serial.printf("[%u] Received: %s\n", num, payload);
        
        String message = String((char*)payload);
        
        // Parse JSON command
        StaticJsonDocument<200> doc;
        DeserializationError error = deserializeJson(doc, message);
        
        if (!error) {
          // Xử lý lệnh có tham số JSON
          if (doc.containsKey("command")) {
            String cmd = doc["command"].as<String>();
            
            if (cmd == "START") {
              isRunning = true;
              digitalWrite(LED_PIN, HIGH);
              secondsElapsed = 0;
              stepCount = 0;
              calorie = 0.0;
              alarmTriggered = false;
            } 
            else if (cmd == "STOP") {
              isRunning = false;
              digitalWrite(LED_PIN, LOW);
            } 
            else if (cmd == "RESET") {
              stepCount = 0;
              calorie = 0.0;
              secondsElapsed = 0;
              alarmTriggered = false;
              digitalWrite(LED_PIN, LOW);
            }
            else if (cmd == "SET_WEIGHT" && doc.containsKey("value")) {
              USER_WEIGHT_KG = doc["value"].as<float>();
              Serial.printf("Weight updated: %.1f kg\n", USER_WEIGHT_KG);
            }
            else if (cmd == "SET_ALARM" && doc.containsKey("value")) {
              alarmTimeSeconds = doc["value"].as<unsigned long>();
              alarmTriggered = false;
              Serial.printf("Alarm set: %lu seconds\n", alarmTimeSeconds);
            }
            else if (cmd == "STOP_ALARM") {
              alarmTriggered = false;
              digitalWrite(LED_PIN, isRunning ? HIGH : LOW);
            }
          }
        } else {
          // Xử lý lệnh text đơn giản (backward compatible)
          if (message == "START") {
            isRunning = true;
            digitalWrite(LED_PIN, HIGH);
            secondsElapsed = 0;
            stepCount = 0;
            calorie = 0.0;
          } else if (message == "STOP") {
            isRunning = false;
            digitalWrite(LED_PIN, LOW);
          } else if (message == "RESET") {
            stepCount = 0;
            calorie = 0.0;
            secondsElapsed = 0;
          }
        }
      }
      break;
  }
}

// --- Hàm hiển thị ---
void showRunningScreen() {
  display.clearDisplay();

  // Hiển thị pin và cân nặng
  display.setCursor(0, 0);
  display.setTextSize(1);
  display.printf("Bat:%.0f%% W:%.0fkg", batteryPercent, USER_WEIGHT_KG);

  // Step & Calorie
  display.setCursor(0, 12);
  display.printf("Steps: %d", stepCount);

  display.setCursor(0, 24);
  display.printf("Kcal: %.1f", calorie);

  // Nhịp tim
  display.setCursor(0, 36);
  if (heartRate > 0) {
    display.printf("HR: %.1f bpm", heartRate);
  } else {
    display.print("HR: ---");
  }

  // SpO2
  display.setCursor(0, 48);
  if (spO2 > 0) {
    display.printf("SpO2: %d%%", spO2);
  } else {
    display.print("SpO2: ---");
  }

  // Đồng hồ
  display.setCursor(72, 48);
  unsigned long hours = secondsElapsed / 3600;
  unsigned long minutes = (secondsElapsed / 60) % 60;
  unsigned long seconds = secondsElapsed % 60;
  display.printf("%02lu:%02lu:%02lu", hours, minutes, seconds);

  // Hiển thị thời gian hẹn nếu có (thêm dấu * nếu đang báo thức)
  if (alarmTimeSeconds > 0) {
    display.setCursor(0, 56);
    unsigned long alarmHours = alarmTimeSeconds / 3600;
    unsigned long alarmMinutes = (alarmTimeSeconds / 60) % 60;
    if (alarmTriggered) {
      display.printf("*Alarm:%02lu:%02lu*", alarmHours, alarmMinutes);
    } else {
      display.printf("Alarm:%02lu:%02lu", alarmHours, alarmMinutes);
    }
  }

  display.display();
}

void showWiFiInfo() {
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("WiFi Connected!");
  display.println();
  display.print("IP: ");
  display.println(WiFi.localIP());
  display.println();
  display.println("WebSocket: :81");
  display.display();
}

// --- Setup ---
void setup() {
  Serial.begin(115200);
  Serial.println("\n\nInitializing...");

  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), toggleRunning, FALLING);

  analogReadResolution(12);
  pinMode(BATTERY_PIN, INPUT);

  Wire.begin(4, 5);

  // OLED
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("OLED not found!");
  }
  display.setTextColor(SSD1306_WHITE);
  display.clearDisplay();
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println("Connecting WiFi...");
  display.display();

  // Kết nối WiFi
  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected!");
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
    
    showWiFiInfo();
    delay(3000);
  } else {
    Serial.println("\nWiFi connection failed!");
    display.clearDisplay();
    display.setCursor(0, 0);
    display.println("WiFi Failed!");
    display.display();
    delay(2000);
  }

  // MPU6050
  mpu.initialize();
  if (!mpu.testConnection()) {
    Serial.println("MPU6050 not found!");
  }

  // MAX30100
  Serial.println("Initializing MAX30100...");
  if (!pox.begin()) {
    Serial.println("MAX30100 FAILED!");
  }
  pox.setIRLedCurrent(MAX30100_LED_CURR_7_6MA);

  // WebSocket Server
  webSocket.begin();
  webSocket.onEvent(webSocketEvent);
  Serial.println("WebSocket server started on port 81");

  // Timer 1Hz
  timer = timerBegin(0, 80, true);
  timerAttachInterrupt(timer, &onTimer, true);
  timerAlarmWrite(timer, 1000000, true);
  timerAlarmEnable(timer);

  Serial.println("System ready!");
  display.clearDisplay();
  display.display();
}

// --- Loop ---
void loop() {
  webSocket.loop();
  pox.update();

  // Xử lý nhấp nháy LED khi báo thức
  if (alarmTriggered) {
    if (millis() - lastBlinkTime >= blinkInterval) {
      ledBlinkState = !ledBlinkState;
      digitalWrite(LED_PIN, ledBlinkState);
      lastBlinkTime = millis();
    }
  }

  if (isRunning) {
    int16_t ax, ay, az, gx, gy, gz;
    mpu.getMotion6(&ax, &ay, &az, &gx, &gy, &gz);

    float currentAccelMag = sqrt((float)ax * ax + (float)ay * ay + (float)az * az) / 16384.0;

    if (currentAccelMag > STEP_THRESHOLD &&
        currentAccelMag > lastAccelMag &&
        millis() - lastStepTime > 300) {

      stepCount++;
      calorie += CALORIES_PER_STEP_KG * USER_WEIGHT_KG;
      lastStepTime = millis();

      Serial.print("Step! Accel: ");
      Serial.println(currentAccelMag);

      updateDisplayFlag = true;
    }
    lastAccelMag = currentAccelMag;

    if (millis() - tsLastReport > REPORTING_PERIOD_MS) {
      heartRate = pox.getHeartRate();
      spO2 = pox.getSpO2();
      tsLastReport = millis();
      updateDisplayFlag = true;
    }
  }

  batteryPercent = readBatteryPercent();

  if (updateDisplayFlag) {
    showRunningScreen();
    updateDisplayFlag = false;
  }

  // Gửi dữ liệu qua WebSocket mỗi 500ms
  if (millis() - lastWebSocketSend > 500) {
    sendDataToClients();
    lastWebSocketSend = millis();
  }

  delay(50);
}