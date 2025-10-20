#include <Arduino.h>
//--------- lib---------------
#include <WiFi.h>
#include <WebServer.h>
#include <RtcDS1302.h>
#include <ThreeWire.h>
#include <ESPmDNS.h>
#include <EEPROM.h>
#define EEPROM_SIZE 32

// ----------------------- Configuration -----------------------
bool autoMode = true;
int morningStartHour = 7;
int nightReturnHour = 18;
int stepInterval = 30;
int motorStepTime = 30;

// ----------------------- EEPROM Functions -----------------------
void saveSettingsToEEPROM()
{
  EEPROM.writeBool(0, autoMode);
  EEPROM.write(1, morningStartHour);
  EEPROM.write(2, nightReturnHour);
  EEPROM.write(3, stepInterval);
  EEPROM.write(4, motorStepTime & 0xFF);
  EEPROM.write(5, (motorStepTime >> 8) & 0xFF);
  EEPROM.commit();
  Serial.println("✅ Settings saved to EEPROM");
}

void loadSettingsFromEEPROM()
{
  autoMode = EEPROM.readBool(0);
  morningStartHour = EEPROM.read(1);
  nightReturnHour = EEPROM.read(2);
  stepInterval = EEPROM.read(3);
  motorStepTime = EEPROM.read(4) | (EEPROM.read(5) << 8);
  Serial.println("✅ Settings loaded from EEPROM");
}

void validateOrResetSettings()
{
  if (morningStartHour > 23)
    morningStartHour = 6;
  if (nightReturnHour > 23)
    nightReturnHour = 18;
  if (stepInterval < 1 || stepInterval > 60)
    stepInterval = 30;
  if (motorStepTime < 20 || motorStepTime > 3000)
    motorStepTime = 30;
}

// ----------------------- Configuration -----------------------
const char *ssid = "solar_track";
const char *password = "admin653";
unsigned long lastAPCheck = 0;
const unsigned long AP_CHECK_INTERVAL = 10000;

const int RELAY_EAST = 26;
const int RELAY_WEST = 14;
const int SENSOR_EAST = 22;
const int SENSOR_WEST = 23;

// ----------------------- Global Variables -----------------------
bool isMovingEast = false;
bool isMovingWest = false;
unsigned long lastMoveTime = 0;
bool returningToEast = false;
unsigned long lastStopTime = 0;
const unsigned long MIN_DIRECTION_CHANGE_DELAY = 500;

ThreeWire myWire(15, 2, 4);
RtcDS1302<ThreeWire> Rtc(myWire);
WebServer server(80);

const char *adminPassword = "kb70503";
bool isAuthenticated = false;

// ----------------------- Step timing (FIXED VARIABLES) -----------------------
bool stepInProgress = false;
unsigned long stepStartTime = 0;
unsigned long stepDurationMs = 0;

// ========== NEW VARIABLES FOR TIME CHANGE PROTECTION ==========
int lastKnownHour = -1;  // Track last known hour to detect time changes
bool timeChanged = false; // Flag to indicate time was changed
unsigned long lastTimeCheck = 0;
const unsigned long TIME_CHECK_INTERVAL = 1000; // Check time every second
bool forceImmediateAction = false; // NEW: Force immediate action after time change

// ----------------------- WiFi Access Point Setup -----------------------
void setupWiFi()
{
  WiFi.softAP(ssid, password);
  Serial.print("Access Point IP Address: ");
  Serial.println(WiFi.softAPIP());
}

void ensureAccessPointActive() {
  if (WiFi.getMode() != WIFI_AP) {
    Serial.println("⚠️ AP mode not active! Restarting AP...");
    WiFi.mode(WIFI_AP);
    WiFi.softAP(ssid, password);
    Serial.print("Access Point IP Address: ");
    Serial.println(WiFi.softAPIP());
  }
}

// ----------------------- Motor Control Functions -----------------------
void stopMotor()
{
  digitalWrite(RELAY_EAST, HIGH);
  digitalWrite(RELAY_WEST, HIGH);
  isMovingEast = false;
  isMovingWest = false;
  lastStopTime = millis();
  
  if (!stepInProgress) {
    stepDurationMs = 0;
  }
  Serial.println("Motor stopped.");
}

void moveEast()
{
  unsigned long now = millis();
  if (now - lastStopTime < MIN_DIRECTION_CHANGE_DELAY) {
    Serial.println("[SAFETY] Too soon to change direction after stop. Command ignored.");
    return;
  }
  if (isMovingWest || (digitalRead(RELAY_WEST) == LOW)) {
    Serial.println("[SAFETY] West relay active! Cannot move East. Stopping motor.");
    stopMotor();
    return;
  }
  if (digitalRead(SENSOR_EAST) == HIGH) {
    Serial.println("East limit reached");
    stopMotor(); // IMPORTANT: Stop motor when limit reached
    return;
  }
  Serial.println("Moving East");
  digitalWrite(RELAY_EAST, LOW);
  digitalWrite(RELAY_WEST, HIGH);
  isMovingEast = true;
  isMovingWest = false;
}

void moveWest()
{
  unsigned long now = millis();
  if (now - lastStopTime < MIN_DIRECTION_CHANGE_DELAY) {
    Serial.println("[SAFETY] Too soon to change direction after stop. Command ignored.");
    return;
  }
  if (isMovingEast || (digitalRead(RELAY_EAST) == LOW)) {
    Serial.println("[SAFETY] East relay active! Cannot move West. Stopping motor.");
    stopMotor();
    return;
  }
  if (digitalRead(SENSOR_WEST) == HIGH) {
    Serial.println("West limit reached");
    stopMotor(); // IMPORTANT: Stop motor when limit reached
    return;
  }
  Serial.println("Moving West");
  digitalWrite(RELAY_WEST, LOW);
  digitalWrite(RELAY_EAST, HIGH);
  isMovingWest = true;
  isMovingEast = false;
}

// ========== NEW FUNCTION: HANDLE TIME CHANGES ==========
void handleTimeChange(int newHour) {
  Serial.println("🕒 Handling time change...");
  
  // If time jumps to night hours, cancel any west steps and stop east movement
  if (newHour >= nightReturnHour) {
    if (stepInProgress && isMovingWest) {
      Serial.println("🕒 Time changed to night - Cancelling west step");
      stopMotor();
      stepInProgress = false;
    }
    // Also stop any east movement if we're moving east
    if (isMovingEast) {
      Serial.println("🕒 Time changed to night - Stopping east movement");
      stopMotor();
    }
    // NEW: Force immediate return to east
    forceImmediateAction = true;
  }
  
  // If time jumps to day hours, ensure we're not stuck in return mode
  if (newHour >= morningStartHour && newHour < nightReturnHour) {
    returningToEast = false;
    // NEW: Stop any east movement immediately when switching to day mode
    if (isMovingEast) {
      Serial.println("🕒 Time changed to day - Stopping east movement");
      stopMotor();
    }
    // NEW: Reset lastMoveTime to allow immediate action
    lastMoveTime = 0; // This will force immediate step
    forceImmediateAction = true;
    Serial.println("🕒 Time changed to day - Ready for immediate west steps");
  }
  
  timeChanged = false;
}

// ========== NEW FUNCTION: DETECT TIME CHANGES ==========
void checkForTimeChanges(int currentHour) {
  if (lastKnownHour == -1) {
    // First run, initialize
    lastKnownHour = currentHour;
    return;
  }
  
  // Check for normal time progression (forward by 1 hour or same hour)
  bool normalProgression = (currentHour == lastKnownHour) || 
                          (currentHour == lastKnownHour + 1) ||
                          (currentHour == 0 && lastKnownHour == 23); // Midnight rollover
  
  // Check for small backward change (time correction of 1 hour)
  bool smallBackwardChange = (currentHour == lastKnownHour - 1) ||
                            (currentHour == 23 && lastKnownHour == 0); // Previous hour
  
  if (!normalProgression && !smallBackwardChange) {
    // Significant time change detected
    timeChanged = true;
    Serial.println("🕒 ⚠️ SIGNIFICANT TIME CHANGE DETECTED!");
    Serial.print("Previous hour: ");
    Serial.print(lastKnownHour);
    Serial.print(" -> Current hour: ");
    Serial.println(currentHour);
    
    // Handle time change immediately
    handleTimeChange(currentHour);
  }
  
  lastKnownHour = currentHour;
}

// ----------------------- Web Server Handlers -----------------------
void handleUnlock()
{
  String password = server.arg("password");
  if (password == adminPassword)
  {
    isAuthenticated = true;
    Serial.println("✅ Password correct. Settings unlocked.");
  }
  else
  {
    isAuthenticated = false;
    Serial.println("❌ Incorrect password.");
  }
  server.sendHeader("Location", "/", true);
  server.send(302, "text/plain", "Redirecting...");
}

void handleRoot()
{
  RtcDateTime now = Rtc.GetDateTime();
  char timeBuffer[20];
  sprintf(timeBuffer, "%02d:%02d:%02d", now.Hour(), now.Minute(), now.Second());

  String html = "<!DOCTYPE html><html><head><title>وحدة التحكم بالطاقة الشمسية</title>"
                "<meta charset='UTF-8'>"
                "<meta name='viewport' content='width=device-width, initial-scale=1'>"
                "<style>"
                "body {text-align:center; font-family:'Segoe UI', Tahoma, Geneva, Verdana, sans-serif; background:#f0f8ff; color:#333; padding:20px; direction:rtl; margin:0;}"
                "h1 {color:#007bff; margin-bottom: 20px; font-size: 24px;}"
                ".container {max-width: 700px; margin: auto; background: white; padding: 25px; border-radius: 15px; box-shadow: 0px 4px 15px rgba(0,0,0,0.2);}"
                ".btn-row {display: flex; flex-wrap: wrap; justify-content: center; gap: 18px; margin: 24px 0 28px 0;}"
                ".btn {padding: 14px 32px; border: none; cursor: pointer; color: #fff; border-radius: 8px; font-size: 18px; text-decoration: none; box-shadow: 0 2px 8px rgba(0,0,0,0.08); transition: background 0.2s, box-shadow 0.2s, transform 0.1s; font-weight: 500; outline: none;}"
                ".btn:active {transform: scale(0.97); box-shadow: 0 1px 4px rgba(0,0,0,0.10);}" 
                ".btn.east {background: linear-gradient(90deg, #28a745 80%, #34d058 100%);} .btn.east:hover {background: #218838;}"
                ".btn.west {background: linear-gradient(90deg, #dc3545 80%, #ff5f6d 100%);} .btn.west:hover {background: #c82333;}"
                ".btn.stop {background: linear-gradient(90deg, #ffc107 80%, #ffe082 100%); color: #222;} .btn.stop:hover {background: #e0a800;}"
                ".btn.save {background: linear-gradient(90deg, #007bff 80%, #00c6ff 100%);} .btn.save:hover {background: #0056b3;}"
                ".btn.time {background: linear-gradient(90deg, #17a2b8 80%, #43e97b 100%);} .btn.time:hover {background: #138496;}"
                "@media (max-width: 600px) {.btn-row {flex-direction: column; gap: 12px;} .btn {width: 100%; font-size: 16px; padding: 12px 0;}}"
                ".settings-box {padding: 20px; background: #f8f9fa; border-radius: 10px; margin-top: 20px; text-align: left; box-shadow: 0px 2px 10px rgba(0,0,0,0.1);}"
                "form {margin-top: 20px;} label {font-weight: bold; margin-right: 10px; display: block; margin-bottom: 5px;}"
                ".inline {display: flex; align-items: center; margin-bottom: 15px;}"
                "input[type='checkbox'] {margin-left: 10px;}"
                "input[type='number'], input[type='password'] {width: 100%; padding: 10px; margin: 5px 0; border: 1px solid #ccc; border-radius: 5px; box-sizing: border-box;}"
                "input[type='number'] {text-align: left;}"
                "input[type='submit'] {width: auto; padding: 10px 20px; cursor: pointer; background: #007bff; color: white; border: none; border-radius: 5px; font-size: 16px; transition: background 0.3s ease;}"
                "input[type='submit']:hover {background: #0056b3;}"
                ".error {color: red; font-weight: bold; margin-top: 10px;}"
                ".success {color: green; font-weight: bold; margin-top: 10px;}"
                ".warning {color: orange; font-weight: bold; margin-top: 10px;}"
                "</style></head><body>"
                ""
                "<div class='container'>"
                "<h1>وحدة التحكم في الألواح الشمسية</h1>";

  if (server.hasArg("error"))
  {
    html += "<p class='error'> كلمة المرور غير صحيحة. تم رفض الوصول.</p>";
  }
  else if (server.hasArg("success"))
  {
    html += "<p class='success'> تمت العملية بنجاح!</p>";
  }
  else if (timeChanged)
  {
    html += "<p class='warning'> ⚠️ تم تغيير الوقت مؤخرًا. تم تعديل التشغيل التلقائي.</p>";
  }

  html += "<p><strong>الوقت الحالي:</strong> " + String(timeBuffer) + "</p>";
  html += "<div class='btn-row'>"
    "<a href='/move?dir=east' class='btn east'>تحرك شرقًا</a>"
    "<a href='/move?dir=west' class='btn west'>تحرك غربًا</a>"
    "<a href='/move?dir=stop' class='btn stop'>إيقاف</a>"
    "</div>";

  html += "<div class='settings-box'>"
          "<h2>ضبط الوقت</h2>"
          "<form action='/settime' method='POST'>"
          "<label>الساعة: <input type='number' name='hour' min='0' max='23'></label>"
          "<label>الدقيقة: <input type='number' name='minute' min='0' max='59'></label>"
          "<label>الثانية: <input type='number' name='second' min='0' max='59'></label>"
          "<label>اليوم: <input type='number' name='day' min='1' max='31'></label>"
          "<label>الشهر: <input type='number' name='month' min='1' max='12'></label>"
          "<label>السنة: <input type='number' name='year' min='2020' max='2099'></label>"
          "<input type='submit' value='ضبط الوقت' class='btn time'></form>"
          "</div>";

  html += "<div class='settings-box'>"
          "<h2>الإعدادات</h2>"
          "<form action='/settings' method='POST'>"
          "<label>كلمة المرور: <input type='password' name='password' required></label>"
          "<div class='inline'>"
          "<label>الوضع الألي:</label>"
          "<input type='checkbox' name='autoMode' " +
          String(autoMode ? "checked" : "") + ">"
                                              "</div>"
                                              "<label>ساعة بدء الصباح: <input type='number' name='morningStart' value='" +
          String(morningStartHour) + "'></label>"
                                     "<label>ساعة العودة الليلية: <input type='number' name='nightReturn' value='" +
          String(nightReturnHour) + "'></label>"
                                    "<label>فاصل الخطوة (دقيقة): <input type='number' name='stepInterval' value='" +
          String(stepInterval) + "'></label>"
                                 "<label>زمن خطوة المحرك (ثانية): <input type='number' name='motorStepTime' value='" +
          String(motorStepTime) + "'></label>"
                                  "<input type='submit' value='حفظ الإعدادات' class='btn save'></form>"
                                  "</div>";

  html += "</div></body></html>";
  server.send(200, "text/html", html);
}

void handleMove()
{
  String direction = server.arg("dir");
  int t = 0;
  if (server.hasArg("t")) {
    t = server.arg("t").toInt();
  }
  bool stepFlag = (server.hasArg("step") && server.arg("step") == "1");

  if (direction == "east") {
    moveEast();
  }
  else if (direction == "west") {
    if (t > 0 || stepFlag) {
      if (stepFlag) t = motorStepTime;
      unsigned long durationMs = (unsigned long)t * 1000UL;
      if (digitalRead(SENSOR_WEST) == HIGH) {
        Serial.println("West limit reached - cannot start timed west move");
      } else if (isMovingEast || (digitalRead(RELAY_EAST) == LOW)) {
        Serial.println("[SAFETY] East relay active! Cannot start timed West move.");
        stopMotor();
      } else {
        Serial.print("Timed West move started for (s): ");
        Serial.println(t);
        moveWest();
        stepStartTime = millis();
        stepDurationMs = durationMs;
        stepInProgress = true;
      }
    } else {
      moveWest();
    }
  }
  else if (direction == "stop") {
    stopMotor();
  }
  server.sendHeader("Location", "/", true);
  server.send(302, "text/plain", "Redirecting...");
}

void handleSettings()
{
  String password = server.arg("password");
  if (password != adminPassword)
  {
    server.sendHeader("Location", "/?error=1", true);
    server.send(302, "text/plain", "Redirecting...");
    return;
  }

  autoMode = server.arg("autoMode") == "on";
  morningStartHour = server.arg("morningStart").toInt();
  nightReturnHour = server.arg("nightReturn").toInt();
  stepInterval = server.arg("stepInterval").toInt();

  if (server.hasArg("motorStepTime"))
  {
    int newMotorStepTime = server.arg("motorStepTime").toInt();
    if (newMotorStepTime >= 20 && newMotorStepTime <= 3000)
    {
      motorStepTime = newMotorStepTime;
      Serial.print("✅ New Motor Step Time (s): ");
      Serial.println(motorStepTime);
    }
    else
    {
      Serial.println("❌ Invalid Motor Step Time. Keeping previous value.");
    }
  }

  saveSettingsToEEPROM();
  server.sendHeader("Location", "/?success=1", true);
  server.send(302, "text/plain", "Redirecting...");
  Serial.println("✅ Settings updated and saved to EEPROM.");
}

void handleSetTime()
{
  int hour = server.arg("hour").toInt();
  int minute = server.arg("minute").toInt();
  int second = server.arg("second").toInt();
  int day = server.arg("day").toInt();
  int month = server.arg("month").toInt();
  int year = server.arg("year").toInt();

  RtcDateTime newTime(year, month, day, hour, minute, second);
  Rtc.SetDateTime(newTime);

  // Set flag when time is manually changed
  timeChanged = true;
  // NEW: Force immediate response to time change
  forceImmediateAction = true;
  lastMoveTime = 0; // Reset to allow immediate action
  
  Serial.println("✅ Time updated successfully. Time change detected.");
  
  server.sendHeader("Location", "/?success=1", true);
  server.send(302, "text/plain", "Redirecting...");
}

// ----------------------- Helper Functions for Auto Mode -----------------------
void startWestStep() {
  Serial.println("🌞 Starting Auto West Step");
  Serial.print("Step duration: ");
  Serial.print(motorStepTime);
  Serial.println(" seconds");
  
  moveWest();
  stepStartTime = millis();
  stepDurationMs = (unsigned long)motorStepTime * 1000UL;
  stepInProgress = true;
}

void handleDaytimeOperation(unsigned long currentMillis) {
  returningToEast = false;
  
  // NEW: Check if we need immediate action after time change
  bool shouldStartStep = false;
  
  if (forceImmediateAction) {
    // Force immediate step after time change
    shouldStartStep = true;
    forceImmediateAction = false;
    Serial.println("🚀 FORCING IMMEDIATE STEP AFTER TIME CHANGE");
  } else if (currentMillis - lastMoveTime >= (stepInterval * 60000UL)) {
    // Normal interval-based step
    shouldStartStep = true;
  }
  
  if (shouldStartStep && 
      !stepInProgress && 
      !isMovingEast && 
      !isMovingWest && 
      digitalRead(SENSOR_WEST) == LOW) {
    
    startWestStep();
  }
}

void handleNighttimeOperation() {
  // NEW: Stop any ongoing movement first when switching modes
  if (forceImmediateAction) {
    if (isMovingEast || isMovingWest) {
      Serial.println("🕒 Stopping current movement for mode change");
      stopMotor();
    }
    forceImmediateAction = false;
  }

  if (stepInProgress && isMovingWest) {
    Serial.println("🌙 Night time - Cancelling west step");
    stopMotor();
    stepInProgress = false;
  }

  // Only move east if we haven't reached the east sensor
  if (digitalRead(SENSOR_EAST) == LOW) {
    if (!isMovingEast && !isMovingWest) {
      Serial.println("🌙 Returning to East position");
      moveEast();
    }
  } else {
    // If east sensor is triggered, stop the motor
    if (isMovingEast) {
      Serial.println("✅ Reached East Position - Stopping motor");
      stopMotor();
    }
  }
}

// ----------------------- Setup and Loop -----------------------
void setup()
{
  Serial.begin(115200);
  delay(5000);

  EEPROM.begin(EEPROM_SIZE);
  loadSettingsFromEEPROM();
  validateOrResetSettings();

  pinMode(RELAY_EAST, OUTPUT);
  pinMode(RELAY_WEST, OUTPUT);
  digitalWrite(RELAY_EAST, HIGH);
  digitalWrite(RELAY_WEST, HIGH);

  pinMode(SENSOR_EAST, INPUT_PULLDOWN);
  pinMode(SENSOR_WEST, INPUT_PULLDOWN);

  setupWiFi();
  Rtc.Begin();

  server.on("/", handleRoot);
  server.on("/move", handleMove);
  server.on("/settings", HTTP_POST, handleSettings);
  server.on("/settime", HTTP_POST, handleSetTime);
  server.on("/unlock", HTTP_POST, handleUnlock);
  server.begin();

  Serial.println("✅ Web server started");
}

void loop()
{
  server.handleClient();

  if (millis() - lastAPCheck > AP_CHECK_INTERVAL) {
    lastAPCheck = millis();
    ensureAccessPointActive();
  }

  RtcDateTime now = Rtc.GetDateTime();
  int currentHour = now.Hour();
  unsigned long currentMillis = millis();

  // ========== NEW: CHECK FOR TIME CHANGES ==========
  if (millis() - lastTimeCheck > TIME_CHECK_INTERVAL) {
    lastTimeCheck = millis();
    checkForTimeChanges(currentHour);
  }

  if (isMovingEast && isMovingWest) {
    stopMotor();
    Serial.println("⚠️ Error: Both relays active! Stopping motor.");
  }

  // Step timing check
  if (stepInProgress && (currentMillis - stepStartTime >= stepDurationMs)) {
    Serial.println("🕒 Step time completed - Stopping motor");
    stopMotor();
    stepInProgress = false;
    stepDurationMs = 0;
    lastMoveTime = currentMillis;
  }

  // Check sensor limits and stop motor if reached
  if (digitalRead(SENSOR_WEST) == HIGH && isMovingWest) {
    Serial.println("🛑 West limit reached - Stopping motor");
    stopMotor();
    stepInProgress = false;
    lastMoveTime = currentMillis;
  }

  if (digitalRead(SENSOR_EAST) == HIGH && isMovingEast) {
    Serial.println("🛑 East limit reached - Stopping motor");
    stopMotor();
    lastMoveTime = currentMillis;
  }

  if (autoMode) {
    if (currentHour >= morningStartHour && currentHour < nightReturnHour) {
      handleDaytimeOperation(currentMillis);
    }
    else if (currentHour >= nightReturnHour) {
      handleNighttimeOperation();
    }
  }

  if (stepInProgress && !isMovingWest && !isMovingEast) {
    Serial.println("⚠️ Cleaning up orphaned step state");
    stepInProgress = false;
    stepDurationMs = 0;
  }
}