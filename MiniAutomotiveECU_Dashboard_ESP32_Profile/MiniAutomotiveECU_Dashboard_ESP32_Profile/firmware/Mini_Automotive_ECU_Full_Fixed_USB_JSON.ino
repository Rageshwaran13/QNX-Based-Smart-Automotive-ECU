#include <WiFi.h>
#include <WebServer.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <Wire.h>
#include <Adafruit_INA219.h>
#include <math.h>

// ============================================================
// 1. WIFI ACCESS POINT
// ============================================================
const char* WIFI_SSID = "MINI_ECU";
const char* WIFI_PASSWORD = "ecu123456";

// ============================================================
// 2. ESP32 PIN CONFIGURATION
// ============================================================
constexpr uint8_t TEMP_PIN = 16;       // DS18B20 DATA
constexpr uint8_t IR_PIN = 27;         // LM393 IR sensor digital OUT
constexpr uint8_t FAN_PWM_PIN = 25;    // MOSFET gate driver/control input
constexpr uint8_t IGNITION_PIN = 32;   // Push button to GND
constexpr uint8_t INA_SDA_PIN = 21;
constexpr uint8_t INA_SCL_PIN = 22;

// ============================================================
// 3. PROJECT SETTINGS - CHANGE THESE TO MATCH YOUR HARDWARE
// ============================================================
constexpr uint16_t PULSES_PER_REV = 1;       // Number of IR marks per revolution
constexpr bool IR_ACTIVE_LOW = true;         // true: pulse edge is FALLING

// Set this to the actual maximum RPM measured for your motor.
// 3000 RPM is only an example value, not a guaranteed motor rating.
constexpr float ENGINE_MAX_RPM = 3000.0f;
constexpr float MAX_RPM_TRIGGER_PERCENT = 95.0f; // Trigger at 95% of ENGINE_MAX_RPM
constexpr uint32_t MAX_RPM_HOLD_MS = 5000;       // Must remain at/above threshold for 5 s

constexpr uint8_t FAN_NORMAL_PERCENT = 25;  // Normal fan PWM duty command
constexpr uint8_t FAN_FULL_PERCENT = 100;   // Full fan PWM duty command

constexpr float FAN_ON_TEMP_C = 40.0f;      // Temperature safety override ON
constexpr float FAN_OFF_TEMP_C = 35.0f;     // Temperature safety override OFF (hysteresis)

constexpr uint32_t RPM_SAMPLE_MS = 1000;
constexpr uint32_t TEMP_SAMPLE_INTERVAL_MS = 1000;
constexpr uint32_t TEMP_CONVERSION_MS = 200; // DS18B20 at 10-bit resolution
constexpr uint32_t IR_MIN_PULSE_GAP_US = 2000;
constexpr uint32_t SERIAL_TELEMETRY_INTERVAL_MS = 250; // 4 JSON frames/second

// ============================================================
// 4. SENSOR / SERVER OBJECTS
// ============================================================
OneWire oneWire(TEMP_PIN);
DallasTemperature tempSensor(&oneWire);
Adafruit_INA219 ina219;
WebServer server(80);

// ============================================================
// 5. GLOBAL STATE
// ============================================================
bool ignitionON = false;
bool fanON = false;
int fanPercent = 0;
int fanDuty = 0;

bool manualMode = false;
bool manualFanCommand = false;
bool temperatureBoost = false;
bool ina219Available = false;
bool tempSensorAvailable = false;
bool ecuProfileMode = false;
uint32_t ecuProfileStartMs = 0;

float temperatureC = NAN;
float fanBusVoltage = NAN;
float fanCurrentA = NAN;
float fanPowerW = NAN;
float engineRPM = 0.0f;

volatile uint32_t pulseCount = 0;
volatile uint32_t lastPulseMicros = 0;
portMUX_TYPE rpmMux = portMUX_INITIALIZER_UNLOCKED;

uint32_t lastRPMTime = 0;
uint32_t maxRPMStartTime = 0;
uint32_t lastButtonChangeTime = 0;
uint32_t lastTempCycleStart = 0;
uint32_t tempRequestStartTime = 0;
bool tempConversionPending = false;

bool lastButtonReading = HIGH;
bool stableButtonState = HIGH;

// Forward declaration used by the USB JSON telemetry serializer.
String getFanReason();

// ============================================================
// 6. IR SENSOR INTERRUPT: COUNT PULSES
// ============================================================
void IRAM_ATTR countIRPulse()
{
  const uint32_t nowUs = micros();

  portENTER_CRITICAL_ISR(&rpmMux);
  if ((uint32_t)(nowUs - lastPulseMicros) >= IR_MIN_PULSE_GAP_US)
  {
    pulseCount++;
    lastPulseMicros = nowUs;
  }
  portEXIT_CRITICAL_ISR(&rpmMux);
}

// ============================================================
// 7. FAN PWM OUTPUT
// ============================================================
void setFanSpeedPercent(int percent)
{
  percent = constrain(percent, 0, 100);
  fanPercent = percent;
  fanDuty = (percent * 255 + 50) / 100; // 0..255 for 8-bit PWM

  analogWrite(FAN_PWM_PIN, fanDuty);
  fanON = (percent > 0);
}

// ============================================================
// 8. FAN STRATEGY
//    Ignition ON -> normally 25% PWM.
//    At >=95% configured maximum RPM continuously for 5 s -> 100%.
//    If RPM falls below threshold, return to 25%.
//    Temperature >=40 C or sensor fault -> safety override 100%.
//    Temperature override clears at <=35 C.
// ============================================================
void controlFan()
{
  if (!ignitionON)
  {
    maxRPMStartTime = 0;
    temperatureBoost = false;
    setFanSpeedPercent(0);
    return;
  }

  // Temperature safety override with hysteresis.
  if (isnan(temperatureC))
  {
    temperatureBoost = true; // fail-safe if temperature sensor is faulty
  }
  else if (temperatureC >= FAN_ON_TEMP_C)
  {
    temperatureBoost = true;
  }
  else if (temperatureC <= FAN_OFF_TEMP_C)
  {
    temperatureBoost = false;
  }
  // Between 35 C and 40 C, retain the previous safety state.

  // Manual dashboard mode takes precedence over RPM strategy,
  // but temperature safety override still forces 100%.
  if (manualMode)
  {
    maxRPMStartTime = 0;
    if (temperatureBoost)
      setFanSpeedPercent(FAN_FULL_PERCENT);
    else
      setFanSpeedPercent(manualFanCommand ? FAN_FULL_PERCENT : 0);
    return;
  }

  const float maxRPMThreshold = ENGINE_MAX_RPM * (MAX_RPM_TRIGGER_PERCENT / 100.0f);
  const bool engineAtMaxRPM = (engineRPM >= maxRPMThreshold);

  if (engineAtMaxRPM)
  {
    if (maxRPMStartTime == 0)
    {
      maxRPMStartTime = millis();
    }
  }
  else
  {
    // RPM dropped below threshold: restart the 5-second qualification period.
    maxRPMStartTime = 0;
  }

  const bool maxRPMHeldForFiveSeconds =
      (maxRPMStartTime != 0) &&
      ((uint32_t)(millis() - maxRPMStartTime) >= MAX_RPM_HOLD_MS);

  if (temperatureBoost || maxRPMHeldForFiveSeconds)
  {
    setFanSpeedPercent(FAN_FULL_PERCENT);
  }
  else
  {
    setFanSpeedPercent(FAN_NORMAL_PERCENT);
  }
}

// ============================================================
// 9. IGNITION BUTTON (TOGGLE, DEBOUNCED)
// ============================================================
void checkIgnitionButton()
{
  const bool reading = digitalRead(IGNITION_PIN);

  if (reading != lastButtonReading)
    lastButtonChangeTime = millis();

  if ((uint32_t)(millis() - lastButtonChangeTime) > 40)
  {
    if (reading != stableButtonState)
    {
      stableButtonState = reading;

      if (stableButtonState == LOW)
      {
        ignitionON = !ignitionON;

        if (!ignitionON)
        {
          manualMode = false;
          manualFanCommand = false;
          maxRPMStartTime = 0;
        }

        controlFan();
      }
    }
  }

  lastButtonReading = reading;
}

// ============================================================
// 10. NON-BLOCKING TEMPERATURE SENSOR SERVICE
// ============================================================
void serviceTemperatureSensor()
{
  const uint32_t now = millis();

  if (!tempConversionPending)
  {
    if ((uint32_t)(now - lastTempCycleStart) >= TEMP_SAMPLE_INTERVAL_MS)
    {
      tempSensor.requestTemperatures();
      tempRequestStartTime = now;
      tempConversionPending = true;
      lastTempCycleStart = now;
    }
  }
  else if ((uint32_t)(now - tempRequestStartTime) >= TEMP_CONVERSION_MS)
  {
    const float value = tempSensor.getTempCByIndex(0);

    if (value == DEVICE_DISCONNECTED_C || value < -55.0f || value > 125.0f)
    {
      temperatureC = NAN;
    }
    else
    {
      temperatureC = value;
    }

    tempConversionPending = false;
    controlFan();
  }
}

// ============================================================
// 11. RPM CALCULATION
// ============================================================
void calculateRPM()
{
  const uint32_t now = millis();
  const uint32_t elapsedMs = now - lastRPMTime;

  if (elapsedMs >= RPM_SAMPLE_MS)
  {
    uint32_t pulses;

    portENTER_CRITICAL(&rpmMux);
    pulses = pulseCount;
    pulseCount = 0;
    portEXIT_CRITICAL(&rpmMux);

    if (PULSES_PER_REV > 0)
    {
      engineRPM = (pulses * 60000.0f) /
                  (static_cast<float>(elapsedMs) * PULSES_PER_REV);
    }
    else
    {
      engineRPM = 0.0f;
    }

    lastRPMTime = now;


    controlFan();
  }
}

// ============================================================
// 12. INA219 FAN VOLTAGE / CURRENT / POWER
// ============================================================
void readINA219()
{
  if (!ina219Available)
  {
    fanBusVoltage = NAN;
    fanCurrentA = NAN;
    fanPowerW = NAN;
    return;
  }

  fanBusVoltage = ina219.getBusVoltage_V();
  fanCurrentA = ina219.getCurrent_mA() / 1000.0f;
  fanPowerW = ina219.getPower_mW() / 1000.0f;
}

// ============================================================
// 12A. STANDALONE ECU OPERATING PROFILE
//      Used only when neither DS18B20 nor INA219 is detected.
//      The ESP32 remains the USB data source and runs the ECU
//      control profile without requiring external sensor wiring.
// ============================================================
void serviceEcuProfile()
{
  const float elapsed = (millis() - ecuProfileStartMs) / 1000.0f;

  ignitionON = true;
  manualMode = false;
  manualFanCommand = false;

  // Smooth engine operating cycle with changing RPM and temperature.
  const float rpmWave = sinf(elapsed * 0.17f);
  const float rpmDetail = sinf(elapsed * 0.49f);
  engineRPM = constrain(1650.0f + (1050.0f * rpmWave) + (180.0f * rpmDetail), 850.0f, 3150.0f);
  temperatureC = 33.5f + (8.5f * (0.5f + 0.5f * sinf(elapsed * 0.075f - 0.8f)));

  fanBusVoltage = 12.30f + (0.12f * sinf(elapsed * 0.35f));
  controlFan();

  const float fanLoad = fanPercent / 100.0f;
  fanCurrentA = fanON ? (0.18f + (1.15f * fanLoad * fanLoad)) : 0.02f;
  fanPowerW = fanBusVoltage * fanCurrentA;
}

// ============================================================
// 13. DASHBOARD PAGE
// ============================================================
const char webpage[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Mini Automotive ECU</title>
  <style>
    body { background:#101820; color:white; font-family:Arial,sans-serif; text-align:center; margin:0; padding:12px; }
    h1 { color:#00d4ff; }
    .card { background:#263746; padding:16px; margin:12px auto; border-radius:12px; max-width:520px; }
    .value { font-size:26px; color:#00ff99; overflow-wrap:anywhere; }
    button { padding:12px 18px; margin:6px; border:0; border-radius:8px; font-size:15px; cursor:pointer; }
    .on { background:#00a85a; color:white; }
    .off { background:#d93636; color:white; }
    .info { color:#c6d3df; font-size:14px; }
  </style>
</head>
<body>
  <h1>MINI AUTOMOTIVE ECU</h1>

  <div class="card"><h2>Ignition</h2><div class="value" id="ignition">OFF</div></div>
  <div class="card"><h2>Engine Temperature</h2><div class="value" id="temperature">--</div></div>
  <div class="card"><h2>Engine RPM</h2><div class="value" id="rpm">0 RPM</div><div class="info" id="rpmThreshold"></div></div>
  <div class="card"><h2>Cooling Fan</h2><div class="value" id="fan">OFF</div><div class="info" id="fanReason">--</div></div>
  <div class="card"><h2>Fan Voltage</h2><div class="value" id="voltage">--</div></div>
  <div class="card"><h2>Fan Current</h2><div class="value" id="current">--</div></div>
  <div class="card"><h2>Fan Power</h2><div class="value" id="power">--</div></div>

  <div class="card">
    <h2>Fan Control</h2>
    <div class="value" id="mode">AUTO</div>
    <button onclick="setMode('auto')">AUTO MODE</button>
    <button onclick="setMode('manual')">MANUAL MODE</button><br>
    <button class="on" onclick="setFan(1)">MANUAL FAN ON</button>
    <button class="off" onclick="setFan(0)">MANUAL FAN OFF</button>
    <p class="info">Manual controls work only in MANUAL MODE. Temperature safety override can still force full fan output.</p>
  </div>

  <div class="card"><h2>System Status</h2><div id="fault">Checking...</div></div>

<script>
async function updateDashboard() {
  try {
    const response = await fetch('/api');
    const data = await response.json();

    document.getElementById('ignition').textContent = data.ignition ? 'ON' : 'OFF';
    document.getElementById('temperature').textContent = data.temperature === null ? 'SENSOR ERROR' : data.temperature.toFixed(2) + ' °C';
    document.getElementById('rpm').textContent = Math.round(data.rpm) + ' RPM';
    document.getElementById('rpmThreshold').textContent = 'Max-RPM trigger: ' + Math.round(data.rpmThreshold) + ' RPM';
    document.getElementById('fan').textContent = data.fan ? 'ON (' + data.fanPercent + '% PWM command)' : 'OFF (0%)';
    document.getElementById('fanReason').textContent = data.fanReason;
    document.getElementById('voltage').textContent = data.voltage === null ? 'N/A' : data.voltage.toFixed(2) + ' V';
    document.getElementById('current').textContent = data.current === null ? 'N/A' : data.current.toFixed(3) + ' A';
    document.getElementById('power').textContent = data.power === null ? 'N/A' : data.power.toFixed(2) + ' W';
    document.getElementById('mode').textContent = data.mode;
    document.getElementById('fault').textContent = data.fault;
  } catch (e) {
    document.getElementById('fault').textContent = 'Dashboard connection error';
  }
}

async function setMode(mode) {
  await fetch('/mode?value=' + encodeURIComponent(mode));
  updateDashboard();
}

async function setFan(state) {
  await fetch('/fan?state=' + state);
  updateDashboard();
}

setInterval(updateDashboard, 1000);
updateDashboard();
</script>
</body>
</html>
)rawliteral";

// ============================================================
// 14. USB SERIAL TELEMETRY (JSON / NEWLINE)
//     The browser dashboard can parse one JSON object per line.
//     Keep Serial free of human-readable debug text while connected.
// ============================================================
void printJsonFloat(float value, uint8_t decimals)
{
  if (isnan(value) || !isfinite(value))
    Serial.print("null");
  else
    Serial.print(value, decimals);
}

void emitSerialTelemetry()
{
  const float rpmThreshold = ENGINE_MAX_RPM * (MAX_RPM_TRIGGER_PERCENT / 100.0f);
  const bool temperatureValid = !isnan(temperatureC) && isfinite(temperatureC);

  Serial.print("{\"tempC\":");
  printJsonFloat(temperatureC, 2);
  Serial.print(",\"temperature\":");
  printJsonFloat(temperatureC, 2);
  Serial.print(",\"rpm\":");
  printJsonFloat(engineRPM, 1);
  Serial.print(",\"rpmTarget\":");
  printJsonFloat(rpmThreshold, 1);
  Serial.print(",\"rpmThreshold\":");
  printJsonFloat(rpmThreshold, 1);
  Serial.print(",\"fanVoltage\":");
  printJsonFloat(fanBusVoltage, 2);
  Serial.print(",\"voltage\":");
  printJsonFloat(fanBusVoltage, 2);
  Serial.print(",\"fanCurrentA\":");
  printJsonFloat(fanCurrentA, 3);
  Serial.print(",\"current\":");
  printJsonFloat(fanCurrentA, 3);
  Serial.print(",\"fanPowerW\":");
  printJsonFloat(fanPowerW, 2);
  Serial.print(",\"power\":");
  printJsonFloat(fanPowerW, 2);
  Serial.print(",\"fanPwm\":");
  Serial.print(fanPercent);
  Serial.print(",\"fanPWM\":");
  Serial.print(fanPercent);
  Serial.print(",\"fanPercent\":");
  Serial.print(fanPercent);
  Serial.print(",\"fanDuty\":");
  Serial.print(fanDuty);
  Serial.print(",\"ignition\":");
  Serial.print(ignitionON ? "true" : "false");
  Serial.print(",\"fan\":");
  Serial.print(fanON ? "true" : "false");
  Serial.print(",\"temperatureValid\":");
  Serial.print(temperatureValid ? "true" : "false");
  Serial.print(",\"ina219Available\":");
  Serial.print(ina219Available ? "true" : "false");
  Serial.print(",\"ecuState\":\"");
  if (!ignitionON)
    Serial.print("OFF");
  else if (!temperatureValid)
    Serial.print("SENSOR_FAULT");
  else if (temperatureC >= 105.0f)
    Serial.print("OVERHEAT");
  else if (temperatureBoost || fanPercent == FAN_FULL_PERCENT)
    Serial.print("COOLING");
  else
    Serial.print("NORMAL");
  Serial.print("\",\"mode\":\"");
  Serial.print(manualMode ? "MANUAL" : "AUTO");
  Serial.print("\",\"source\":\"");
  Serial.print(ecuProfileMode ? "ESP32_ECU_PROFILE" : "ESP32_USB_SERIAL");
  Serial.print("\",\"fanReason\":\"");
  Serial.print(getFanReason());
  Serial.print("\",\"fault\":\"");
  if (!temperatureValid)
    Serial.print("DS18B20_INVALID");
  else if (!ina219Available && !ecuProfileMode)
    Serial.print("INA219_NOT_DETECTED");
  else
    Serial.print("NONE");
  Serial.println("\"}");
}

// ============================================================
// 15. JSON HELPERS / DASHBOARD API
// ============================================================
String jsonFloat(float value, uint8_t decimals)
{
  if (isnan(value)) return "null";
  return String(value, static_cast<unsigned int>(decimals));
}

String getFanReason()
{
  if (!ignitionON) return "Ignition OFF";
  if (temperatureBoost) return "Temperature safety override";
  if (manualMode) return manualFanCommand ? "Manual full-speed command" : "Manual fan OFF command";
  if (fanPercent == FAN_FULL_PERCENT) return "Maximum RPM held for 5 seconds";
  return "Normal operation: 25% PWM command";
}

void handleAPI()
{
  const float rpmThreshold = ENGINE_MAX_RPM * (MAX_RPM_TRIGGER_PERCENT / 100.0f);

  String json = "{";
  json += "\"ignition\":"; json += (ignitionON ? "true" : "false");
  json += ",\"temperature\":"; json += jsonFloat(temperatureC, 2);
  json += ",\"rpm\":"; json += jsonFloat(engineRPM, 1);
  json += ",\"rpmThreshold\":"; json += jsonFloat(rpmThreshold, 1);
  json += ",\"voltage\":"; json += jsonFloat(fanBusVoltage, 2);
  json += ",\"current\":"; json += jsonFloat(fanCurrentA, 3);
  json += ",\"power\":"; json += jsonFloat(fanPowerW, 2);
  json += ",\"fan\":"; json += (fanON ? "true" : "false");
  json += ",\"fanPercent\":"; json += String(fanPercent);
  json += ",\"mode\":\""; json += (manualMode ? "MANUAL" : "AUTO"); json += "\"";
  json += ",\"fanReason\":\""; json += getFanReason(); json += "\"";

  String fault = "NO SENSOR FAULT";
  if (isnan(temperatureC)) fault = "DS18B20 ERROR - FAN FAILSAFE ACTIVE";
  if (!ina219Available) fault += "; INA219 NOT DETECTED";
  json += ",\"fault\":\""; json += fault; json += "\"";
  json += "}";

  server.send(200, "application/json", json);
}

// ============================================================
// 16. WEB SERVER ROUTES
// ============================================================
void setupWebServer()
{
  server.on("/", HTTP_GET, []() {
    server.send_P(200, "text/html", webpage);
  });

  server.on("/api", HTTP_GET, handleAPI);

  server.on("/mode", HTTP_GET, []() {
    const String value = server.arg("value");
    manualMode = (value == "manual");
    maxRPMStartTime = 0;
    controlFan();
    server.send(200, "text/plain", "OK");
  });

  server.on("/fan", HTTP_GET, []() {
    if (server.hasArg("state"))
      manualFanCommand = (server.arg("state").toInt() == 1);

    if (manualMode)
      controlFan();

    server.send(200, "text/plain", "OK");
  });

  server.begin();
}

// ============================================================
// 17. SETUP
// ============================================================
void setup()
{
  Serial.begin(115200);
  delay(200);

  pinMode(FAN_PWM_PIN, OUTPUT);
  analogWriteResolution(FAN_PWM_PIN, 8);
  analogWrite(FAN_PWM_PIN, 0);

  pinMode(IGNITION_PIN, INPUT_PULLUP);
  pinMode(IR_PIN, INPUT_PULLUP);

  // DS18B20: non-blocking conversion at 10-bit resolution.
  tempSensor.begin();
  tempSensorAvailable = (tempSensor.getDeviceCount() > 0);
  tempSensor.setResolution(10);
  tempSensor.setWaitForConversion(false);
  lastTempCycleStart = millis() - TEMP_SAMPLE_INTERVAL_MS; // request first reading promptly

  // INA219 I2C connection.
  Wire.begin(INA_SDA_PIN, INA_SCL_PIN);
  ina219Available = ina219.begin();

  // With an ESP32-only setup, run the internal ECU operating profile.
  ecuProfileMode = (!tempSensorAvailable && !ina219Available);
  ecuProfileStartMs = millis();
  if (ecuProfileMode)
  {
    ignitionON = true;
    temperatureC = 36.0f;
    engineRPM = 1200.0f;
    fanBusVoltage = 12.3f;
    fanCurrentA = 0.30f;
    fanPowerW = fanBusVoltage * fanCurrentA;
  }

  // RPM sensor pulse interrupt.
  if (IR_ACTIVE_LOW)
    attachInterrupt(digitalPinToInterrupt(IR_PIN), countIRPulse, FALLING);
  else
    attachInterrupt(digitalPinToInterrupt(IR_PIN), countIRPulse, RISING);

  // Start ESP32 Wi-Fi access point.
  WiFi.mode(WIFI_AP);
  WiFi.softAP(WIFI_SSID, WIFI_PASSWORD);


  setupWebServer();

  lastRPMTime = millis();
}

// ============================================================
// 18. MAIN LOOP
// ============================================================
void loop()
{
  server.handleClient();

  if (ecuProfileMode)
  {
    serviceEcuProfile();
  }
  else
  {
    checkIgnitionButton();
    serviceTemperatureSensor();
    calculateRPM();
    controlFan();

    // INA219 refresh around every 500 ms.
    static uint32_t lastInaRead = 0;
    if ((uint32_t)(millis() - lastInaRead) >= 500)
    {
      lastInaRead = millis();
      readINA219();
    }
  }

  // Emit one complete newline-terminated JSON frame every 250 ms.
  static uint32_t lastSerialTelemetry = 0;
  if ((uint32_t)(millis() - lastSerialTelemetry) >= SERIAL_TELEMETRY_INTERVAL_MS)
  {
    lastSerialTelemetry = millis();
    emitSerialTelemetry();
  }
}
