#include <Arduino.h>
#include <WiFiManager.h>
#include <ESPAsyncWebServer.h>
#include <ElegantOTA.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>

// --- Pin Definitions ---
const int PIN_PUMP_N = 12;
const int PIN_PUMP_P = 13;
const int PIN_PUMP_K = 14;
const int PIN_PUMP_PH_DOWN = 27;
const int PIN_VALVE_INLET = 26; // Normally Open
const int PIN_VALVE_DRAIN = 25;
const int PIN_SENSOR_PWR = 33;
const int PIN_SENSOR_EC = 34; // Analog
const int PIN_SENSOR_PH = 35; // Analog

// --- Enums & States ---
enum SystemState {
  STATE_SETUP_NEEDED,
  STATE_STABILIZE,
  STATE_BASELINE,
  STATE_MAINTENANCE,
  STATE_FAILSAFE_LOCK,
  STATE_REFRESH_DRAIN,
  STATE_REFRESH_FILL,
  STATE_REFRESH_DOSE
};

struct DoseTask {
  int pin;
  float volume_ml;
  float calib_rate;
  String name;
};

SystemState currentState = STATE_SETUP_NEEDED;

// --- Timers & Internal State ---
unsigned long stateStartTime = 0;
unsigned long lastSensorReadProcessMillis = 0;
unsigned long manualDosingTimeoutMillis = 0;
unsigned long failsafeStartTime = 0;
unsigned long manualInletEndMillis = 0;
unsigned long manualDrainEndMillis = 0;

float targetEC = 0.0; 
float targetPH = 0.0;
float currentEC = 0.0;
float currentPH = 0.0;

bool isDosing = false;
bool manualOverrideActive = false;

// Dosing Queue Trackers
const int MAX_DOSE_TASKS = 4;
DoseTask doseQueue[MAX_DOSE_TASKS];
int currentQueueIndex = 0;
int queueLength = 0;

unsigned long pumpTimer = 0;
unsigned long targetDoseTime = 0;
bool pumpActive = false;

// --- Config Variables ---
String growCycleTitle = "";
String alertWebhookUrl = "";
String alertTargetEmail = "";
float stabilizationTimeMin = 20.0;
float failsafeLockoutMaxHrs = 6.0;
float refreshCycleDays = 28.0;
float sensorSampleIntervalSec = 10.0;
float manualOverrideTimeoutMs = 2000.0;
float ecDeviationThreshold = 0.15;
float phDeviationThreshold = 0.1;
float drainTimeMin = 10.0;
float fillTimeMin = 10.0;

float pumpCalibN_ml_per_30s = 50.0;
float pumpCalibP_ml_per_30s = 50.0;
float pumpCalibK_ml_per_30s = 50.0;
float pumpCalibPH_ml_per_30s = 50.0;

float baselineDoseN_ml = 50.0;
float baselineDoseP_ml = 50.0;
float baselineDoseK_ml = 50.0;
float maintenanceDoseNPK_ml = 10.0;
float maintenanceDosePH_ml = 2.0;

// Web Server
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");


// ==========================================
// UTILITY FUNCTIONS
// ==========================================

/**
 * Converts the SystemState enum into a human-readable text string.
 * This is used for generating log entries and sending UI Dashboard status updates.
 */
String getStateString(SystemState state) {
  switch(state) {
    case STATE_SETUP_NEEDED: return "SETUP_NEEDED";
    case STATE_STABILIZE: return "STABILIZE";
    case STATE_BASELINE: return "BASELINE";
    case STATE_MAINTENANCE: return "MAINTENANCE";
    case STATE_FAILSAFE_LOCK: return "FAILSAFE_LOCK";
    case STATE_REFRESH_DRAIN: return "REFRESH_DRAIN";
    case STATE_REFRESH_FILL: return "REFRESH_FILL";
    case STATE_REFRESH_DOSE: return "REFRESH_DOSE";
    default: return "UNKNOWN";
  }
}

/**
 * Loads configuration settings stored in the ESP32's persistent flash memory (LittleFS).
 * Retrieves dynamic UI data (like target EC) so the system survives power outages.
 */
void loadConfig() {
  if (LittleFS.exists("/config.json")) {
    File file = LittleFS.open("/config.json", "r");
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, file);
    if (!error) {
      if (doc.containsKey("growCycleTitle")) growCycleTitle = doc["growCycleTitle"].as<String>();
      if (doc.containsKey("alertWebhookUrl")) alertWebhookUrl = doc["alertWebhookUrl"].as<String>();
      if (doc.containsKey("alertTargetEmail")) alertTargetEmail = doc["alertTargetEmail"].as<String>();
      if (doc.containsKey("stabilizationTimeMin")) stabilizationTimeMin = doc["stabilizationTimeMin"];
      if (doc.containsKey("failsafeLockoutMaxHrs")) failsafeLockoutMaxHrs = doc["failsafeLockoutMaxHrs"];
      if (doc.containsKey("refreshCycleDays")) refreshCycleDays = doc["refreshCycleDays"];
      if (doc.containsKey("sensorSampleIntervalSec")) sensorSampleIntervalSec = doc["sensorSampleIntervalSec"];
      if (doc.containsKey("manualOverrideTimeoutMs")) manualOverrideTimeoutMs = doc["manualOverrideTimeoutMs"];
      if (doc.containsKey("ecDeviationThreshold")) ecDeviationThreshold = doc["ecDeviationThreshold"];
      if (doc.containsKey("phDeviationThreshold")) phDeviationThreshold = doc["phDeviationThreshold"];
      if (doc.containsKey("drainTimeMin")) drainTimeMin = doc["drainTimeMin"];
      if (doc.containsKey("fillTimeMin")) fillTimeMin = doc["fillTimeMin"];
      if (doc.containsKey("pumpCalibN_ml_per_30s")) pumpCalibN_ml_per_30s = doc["pumpCalibN_ml_per_30s"];
      if (doc.containsKey("pumpCalibP_ml_per_30s")) pumpCalibP_ml_per_30s = doc["pumpCalibP_ml_per_30s"];
      if (doc.containsKey("pumpCalibK_ml_per_30s")) pumpCalibK_ml_per_30s = doc["pumpCalibK_ml_per_30s"];
      if (doc.containsKey("pumpCalibPH_ml_per_30s")) pumpCalibPH_ml_per_30s = doc["pumpCalibPH_ml_per_30s"];
      if (doc.containsKey("baselineDoseN_ml")) baselineDoseN_ml = doc["baselineDoseN_ml"];
      if (doc.containsKey("baselineDoseP_ml")) baselineDoseP_ml = doc["baselineDoseP_ml"];
      if (doc.containsKey("baselineDoseK_ml")) baselineDoseK_ml = doc["baselineDoseK_ml"];
      if (doc.containsKey("maintenanceDoseNPK_ml")) maintenanceDoseNPK_ml = doc["maintenanceDoseNPK_ml"];
      if (doc.containsKey("maintenanceDosePH_ml")) maintenanceDosePH_ml = doc["maintenanceDosePH_ml"];
      if (doc.containsKey("targetEC")) targetEC = doc["targetEC"];
      if (doc.containsKey("targetPH")) targetPH = doc["targetPH"];
    }
    file.close();
  }
}

/**
 * Packages all global configuration variables into a JSON object and writes 
 * it to a file on the ESP32's flash storage (LittleFS).
 */
void saveConfig() {
  JsonDocument doc;
  doc["growCycleTitle"] = growCycleTitle;
  doc["alertWebhookUrl"] = alertWebhookUrl;
  doc["alertTargetEmail"] = alertTargetEmail;
  doc["stabilizationTimeMin"] = stabilizationTimeMin;
  doc["failsafeLockoutMaxHrs"] = failsafeLockoutMaxHrs;
  doc["refreshCycleDays"] = refreshCycleDays;
  doc["sensorSampleIntervalSec"] = sensorSampleIntervalSec;
  doc["manualOverrideTimeoutMs"] = manualOverrideTimeoutMs;
  doc["ecDeviationThreshold"] = ecDeviationThreshold;
  doc["phDeviationThreshold"] = phDeviationThreshold;
  doc["drainTimeMin"] = drainTimeMin;
  doc["fillTimeMin"] = fillTimeMin;
  doc["pumpCalibN_ml_per_30s"] = pumpCalibN_ml_per_30s;
  doc["pumpCalibP_ml_per_30s"] = pumpCalibP_ml_per_30s;
  doc["pumpCalibK_ml_per_30s"] = pumpCalibK_ml_per_30s;
  doc["pumpCalibPH_ml_per_30s"] = pumpCalibPH_ml_per_30s;
  doc["baselineDoseN_ml"] = baselineDoseN_ml;
  doc["baselineDoseP_ml"] = baselineDoseP_ml;
  doc["baselineDoseK_ml"] = baselineDoseK_ml;
  doc["maintenanceDoseNPK_ml"] = maintenanceDoseNPK_ml;
  doc["maintenanceDosePH_ml"] = maintenanceDosePH_ml;
  doc["targetEC"] = targetEC;
  doc["targetPH"] = targetPH;
  
  File file = LittleFS.open("/config.json", "w");
  serializeJson(doc, file);
  file.close();
}

/**
 * Writes a timestamped JSON event to `history.log` on the flash drive.
 * If the log exceeds 500kb, it is automatically wiped to prevent the chip 
 * from crashing due to running out of hard-drive space.
 */
void logHistory(String eventInfo) {
  File file = LittleFS.open("/history.log", "a+");
  if (file.size() > 500000) { 
    file.close();
    LittleFS.remove("/history.log");
    file = LittleFS.open("/history.log", "a+");
  }
  JsonDocument doc;
  doc["time"] = millis(); 
  doc["state"] = getStateString(currentState);
  doc["cycle"] = growCycleTitle;
  doc["ec"] = currentEC;
  doc["ph"] = currentPH;
  doc["event"] = eventInfo;
  
  String output;
  serializeJson(doc, output);
  file.println(output);
  file.close();
}

/**
 * Transitions the primary operating mode of the hydroponic system.
 * Emits a WebSocket broadcast to notify the Web UI so the user stays in sync.
 */
void setState(SystemState newState) {
  currentState = newState;
  stateStartTime = millis();
  logHistory("State changed to " + getStateString(newState));
  ws.textAll("{\"type\":\"state_update\",\"state\":\"" + getStateString(currentState) + "\"}");
}

/**
 * Packages primary telemetry (EC, pH, connection) and broadcasts it to the frontend via WebSockets.
 */
void sendUpdates() {
  JsonDocument doc;
  doc["type"] = "dashboard";
  doc["state"] = getStateString(currentState);
  doc["ec"] = currentEC;
  doc["ph"] = currentPH;
  doc["targetEC"] = targetEC;
  doc["targetPH"] = targetPH;
  
  // Include global config for UI sync
  doc["title"] = growCycleTitle;
  doc["webhook"] = alertWebhookUrl;
  doc["targetEmail"] = alertTargetEmail;
  doc["sampleRate"] = sensorSampleIntervalSec;
  doc["manualTimeout"] = manualOverrideTimeoutMs;
  doc["refreshDays"] = refreshCycleDays;
  doc["stabilizeMin"] = stabilizationTimeMin;
  doc["calN"] = pumpCalibN_ml_per_30s;
  doc["calP"] = pumpCalibP_ml_per_30s;
  doc["calK"] = pumpCalibK_ml_per_30s;
  doc["calPH"] = pumpCalibPH_ml_per_30s;
  doc["baseN"] = baselineDoseN_ml;
  doc["baseP"] = baselineDoseP_ml;
  doc["baseK"] = baselineDoseK_ml;

  // Add timed status and remaining seconds
  unsigned long now = millis();
  doc["inletTimedActive"] = (manualInletEndMillis > now);
  doc["inletTimedRemaining"] = (manualInletEndMillis > now) ? (manualInletEndMillis - now) / 1000 : 0;
  
  doc["drainTimedActive"] = (manualDrainEndMillis > now);
  doc["drainTimedRemaining"] = (manualDrainEndMillis > now) ? (manualDrainEndMillis - now) / 1000 : 0;

  String output;
  serializeJson(doc, output);
  ws.textAll(output);
}

/**
 * Dispatches a POST request to an external Webhook (like Zapier, Make, Discord, etc)
 * Explicitly bound with a 1500ms timeout to ensure the HTTP request doesn't block 
 * the async hardware loop if the DNS resolution fails.
 */
void triggerWebhookAlert(String alertMessage) {
  if (alertWebhookUrl == "") return;
  if (WiFi.status() == WL_CONNECTED) {
    HTTPClient http;
    http.begin(alertWebhookUrl);
    http.setTimeout(1500); 
    http.addHeader("Content-Type", "application/json");
    
    // Explicitly passes target_email to dynamically route emails in Make.com / EmailJS
    String jsonPayload = "{\"target_email\":\"" + alertTargetEmail + "\", \"content\":\"" + alertMessage + "\"}";
    
    int httpCode = http.POST(jsonPayload);
    http.end();
    logHistory("Webhook alert fired (" + String(httpCode) + ")");
  }
}

// ==========================================
// SENSOR & DOSING LOGIC
// ==========================================

/**
 * Asynchronous Sub-State Machine that sequentially reads physical sensor limits.
 * Powers up the sensors only occasionally (dictated by sensorSampleIntervalSec),
 * then explicitly waits 2000ms for circuits to normalize before grabbing voltages.
 */
void processSensors() {
  static enum SensorReadState { IDLE, WAIT_EC, WAIT_PH } sensorState = IDLE;
  static unsigned long sensorTimer = 0;
  
  if (millis() - lastSensorReadProcessMillis < 100) return; 
  lastSensorReadProcessMillis = millis();

  switch(sensorState) {
    case IDLE:
      if (millis() - sensorTimer >= (sensorSampleIntervalSec * 1000.0)) {
        digitalWrite(PIN_SENSOR_PWR, HIGH);
        sensorTimer = millis();
        sensorState = WAIT_EC;
      }
      break;
    case WAIT_EC:
      // Allow 2000ms warmup for EC power circuit explicitly
      if (millis() - sensorTimer >= 2000) {
        // TODO (HARDWARE INTEGRATION): Replace this dummy conversion with your specific EC Probe's math or I2C library call.
        currentEC = analogRead(PIN_SENSOR_EC) * (3.3 / 4095.0); 
        sensorTimer = millis();
        sensorState = WAIT_PH;
      }
      break;
    case WAIT_PH:
      // Allow 2000ms warmup for pH power circuit explicitly
      if (millis() - sensorTimer >= 2000) {
        // TODO (HARDWARE INTEGRATION): Replace this dummy conversion with your specific pH Probe's math or I2C library call.
        currentPH = analogRead(PIN_SENSOR_PH) * (14.0 / 4095.0); 
        digitalWrite(PIN_SENSOR_PWR, LOW);
        sensorState = IDLE;
        sendUpdates(); 
        sensorTimer = millis(); // Reset idle frequency timer
      }
      break;
  }
}

/**
 * Calculates how many milliseconds an electro-mechanical relay must stay ON
 * in order to deliver exactly the target mL of fluid, based on physical calibration data.
 */
unsigned long calcDoseTimeMs(float target_ml, float calib_ml_per_30s) {
  if (calib_ml_per_30s <= 0) return 0;
  return (unsigned long)((target_ml / calib_ml_per_30s) * 30000.0);
}

// -------------------------------------------------------------
// Asynchronous Dosing Engine
// -------------------------------------------------------------

/**
 * Instantiates new DoseTasks into the array queue. 
 * Intelligently ignores any pump that has a target request of 0.0ml. 
 */
void startDosingSequence(float n_ml, float p_ml, float k_ml, float ph_ml) {
    if (isDosing || manualOverrideActive) return;
    
    queueLength = 0;
    currentQueueIndex = 0;
    
    // Only queue pumps that actually need fluid
    if (n_ml > 0) doseQueue[queueLength++] = DoseTask{PIN_PUMP_N, n_ml, pumpCalibN_ml_per_30s, "N"};
    if (p_ml > 0) doseQueue[queueLength++] = DoseTask{PIN_PUMP_P, p_ml, pumpCalibP_ml_per_30s, "P"};
    if (k_ml > 0) doseQueue[queueLength++] = DoseTask{PIN_PUMP_K, k_ml, pumpCalibK_ml_per_30s, "K"};
    if (ph_ml > 0) doseQueue[queueLength++] = DoseTask{PIN_PUMP_PH_DOWN, ph_ml, pumpCalibPH_ml_per_30s, "PH"};
    
    if (queueLength > 0) {
        isDosing = true;
        pumpActive = false;
        failsafeStartTime = millis();
    }
}

/**
 * The non-blocking task runner. Identifies the active `DoseTask` inside the queue,
 * flips the physical relay HIGH, repeatedly checks millis() until total dosing
 * duration is hit, turns it LOW, and automatically iterates to the next array element.
 */
void processDosingQueue() {
    // If we're not running a sequence, or the user is forcing a manual override, pause processing
    if (!isDosing || manualOverrideActive) return;
    
    if (!pumpActive) {
        if (currentQueueIndex >= queueLength) {
            // Queue entirely finished
            isDosing = false;
            pumpActive = false;
            setState(STATE_STABILIZE); // Force a stabilization phase to let water mix
            return;
        }
        
        // Boot up the next task in the queue
        DoseTask& task = doseQueue[currentQueueIndex];
        targetDoseTime = calcDoseTimeMs(task.volume_ml, task.calib_rate);
        digitalWrite(task.pin, HIGH);
        pumpActive = true;
        pumpTimer = millis();
        logHistory("Dosing " + task.name + " Pump: " + String(task.volume_ml) + "ml");
    } 
    else {
        // A pump is actively running, check if its calculated volume timer is complete
        if (millis() - pumpTimer > targetDoseTime) {
            digitalWrite(doseQueue[currentQueueIndex].pin, LOW);
            pumpActive = false;
            currentQueueIndex++; // Move right to the next item
        }
    }
}

/**
 * Evaluates current water metrics against the UI targets. If the water has 
 * drifted beyond tolerance (Threshold), it initiates a sequence to pump NPK or pH formula.
 */
void runMaintenanceDosing() {
  if (isDosing || manualOverrideActive) return;

  float n = 0, p = 0, k = 0, ph = 0;
  
  if (currentEC < targetEC - ecDeviationThreshold) {
      n = maintenanceDoseNPK_ml;
      p = maintenanceDoseNPK_ml;
      k = maintenanceDoseNPK_ml;
  }
  
  if (currentPH > targetPH + phDeviationThreshold) {
      ph = maintenanceDosePH_ml;
  }

  if (n > 0 || ph > 0) {
      startDosingSequence(n, p, k, ph);
  }
}


// ==========================================
// SYSTEM ROUTERS & BOOTSTRAP
// ==========================================

/**
 * Network Controller passing instructions from Web Browser directly to hardware.
 */
void onWsEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len) {
  if (type == WS_EVT_DATA) {
    AwsFrameInfo *info = (AwsFrameInfo*)arg;
    if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) {
      data[len] = 0;
      String msg = (char*)data;
      
      if (msg.startsWith("CMD:")) {
        String cmd = msg.substring(4);
        if (cmd == "N_ON") { digitalWrite(PIN_PUMP_N, HIGH); manualOverrideActive = true; manualDosingTimeoutMillis = millis(); }
        else if (cmd == "N_OFF") { digitalWrite(PIN_PUMP_N, LOW); manualOverrideActive = false; }
        else if (cmd == "P_ON") { digitalWrite(PIN_PUMP_P, HIGH); manualOverrideActive = true; manualDosingTimeoutMillis = millis(); }
        else if (cmd == "P_OFF") { digitalWrite(PIN_PUMP_P, LOW); manualOverrideActive = false; }
        else if (cmd == "K_ON") { digitalWrite(PIN_PUMP_K, HIGH); manualOverrideActive = true; manualDosingTimeoutMillis = millis(); }
        else if (cmd == "K_OFF") { digitalWrite(PIN_PUMP_K, LOW); manualOverrideActive = false; }
        else if (cmd == "PH_ON") { digitalWrite(PIN_PUMP_PH_DOWN, HIGH); manualOverrideActive = true; manualDosingTimeoutMillis = millis(); }
        else if (cmd == "PH_OFF") { digitalWrite(PIN_PUMP_PH_DOWN, LOW); manualOverrideActive = false; }
        else if (cmd == "DRAIN_ON") { digitalWrite(PIN_VALVE_DRAIN, HIGH); }
        else if (cmd == "DRAIN_OFF") { digitalWrite(PIN_VALVE_DRAIN, LOW); }
        else if (cmd == "INLET_ON") { digitalWrite(PIN_VALVE_INLET, HIGH); } 
        else if (cmd.startsWith("VALVE_TIMED:")) {
            int secondColon = cmd.indexOf(':', 12);
            String valve = cmd.substring(12, secondColon);
            int seconds = cmd.substring(secondColon + 1).toInt();
            unsigned long durationMs = (unsigned long)seconds * 1000;
            
            if (valve == "INLET") {
                if (seconds == 0) {
                    manualInletEndMillis = 0;
                    digitalWrite(PIN_VALVE_INLET, LOW); // OPEN (NO Valve)
                } else {
                    manualInletEndMillis = millis() + durationMs;
                    digitalWrite(PIN_VALVE_INLET, HIGH); // CLOSE (NO Valve)
                }
            } else if (valve == "DRAIN") {
                if (seconds == 0) {
                    manualDrainEndMillis = 0;
                    digitalWrite(PIN_VALVE_DRAIN, LOW); // CLOSE
                } else {
                    manualDrainEndMillis = millis() + durationMs;
                    digitalWrite(PIN_VALVE_DRAIN, HIGH); // OPEN
                }
            }
            sendUpdates();
            logHistory("Timed Valve Override Started: " + valve + " (" + String(seconds) + "s)");
        }
      } 
      else if (msg.startsWith("SAVE_CONFIG:")) {
        logHistory("Received Configuration Update");
        String payloadStr = msg.substring(12);
        JsonDocument cfg;
        if (!deserializeJson(cfg, payloadStr)) {
            if (cfg.containsKey("title")) growCycleTitle = cfg["title"].as<String>();
            if (cfg.containsKey("webhook")) alertWebhookUrl = cfg["webhook"].as<String>();
            if (cfg.containsKey("targetEmail")) alertTargetEmail = cfg["targetEmail"].as<String>();
            if (cfg.containsKey("sampleRate")) sensorSampleIntervalSec = cfg["sampleRate"];
            if (cfg.containsKey("manualTimeout")) manualOverrideTimeoutMs = cfg["manualTimeout"];
            if (cfg.containsKey("refreshDays")) refreshCycleDays = cfg["refreshDays"];
            if (cfg.containsKey("stabilizeMin")) stabilizationTimeMin = cfg["stabilizeMin"];
            
            if (cfg.containsKey("calN")) pumpCalibN_ml_per_30s = cfg["calN"];
            if (cfg.containsKey("calP")) pumpCalibP_ml_per_30s = cfg["calP"];
            if (cfg.containsKey("calK")) pumpCalibK_ml_per_30s = cfg["calK"];
            if (cfg.containsKey("calPH")) pumpCalibPH_ml_per_30s = cfg["calPH"];
            
            if (cfg.containsKey("baseN")) baselineDoseN_ml = cfg["baseN"];
            if (cfg.containsKey("baseP")) baselineDoseP_ml = cfg["baseP"];
            if (cfg.containsKey("baseK")) baselineDoseK_ml = cfg["baseK"];
        }
        
        if (currentState == STATE_SETUP_NEEDED) {
          setState(STATE_STABILIZE);
        }
        saveConfig();
        // Notify all clients that config changed
        ws.textAll("{\"type\":\"config_saved\"}");
      }
      else if (msg.startsWith("RESET_CYCLE:")) {
        logHistory("Manual Cycle Reset Initiated");
        setState(STATE_STABILIZE);
      }
      else if(msg.startsWith("GET_CONFIG")) {
        saveConfig(); 
      }
    }
  }
}

/**
 * Standard Arduino bootloader logic. Runs exactly once on power-up.
 */
void setup() {
  Serial.begin(115200);

  // Pin modes
  pinMode(PIN_PUMP_N, OUTPUT);
  pinMode(PIN_PUMP_P, OUTPUT);
  pinMode(PIN_PUMP_K, OUTPUT);
  pinMode(PIN_PUMP_PH_DOWN, OUTPUT);
  pinMode(PIN_VALVE_INLET, OUTPUT);
  pinMode(PIN_VALVE_DRAIN, OUTPUT);
  pinMode(PIN_SENSOR_PWR, OUTPUT);
  
  digitalWrite(PIN_VALVE_INLET, HIGH); // Power the normally open valve to CLOSE it on boot
  digitalWrite(PIN_VALVE_DRAIN, LOW);

  if(!LittleFS.begin(true)){
    Serial.println("An Error has occurred while mounting LittleFS");
    return;
  }

  loadConfig();
  if (growCycleTitle != "") {
    currentState = STATE_STABILIZE; 
    stateStartTime = millis();
  }

  Serial.println("Initializing WiFi...");
#ifdef WOKWI
  Serial.println("Simulation detected: Connecting to Wokwi-GUEST...");
  WiFi.begin("Wokwi-GUEST", "");
#else
  WiFiManager wifiManager;
  wifiManager.autoConnect("Hydroponic_AP"); 
#endif

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("");
  Serial.println("WiFi connected!");
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());

  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

  ElegantOTA.begin(&server);
  server.begin();
  
  logHistory("System Booted");
}

/**
 * Standard Arduino infinite ticker loop. Must cycle thousands of times per 
 * second completely unblocked to keep WebServer responsive.
 */
void loop() {
  processSensors();
  processDosingQueue();

  // Safety Hard Cap: Prevents a manual UI override from getting permanently stuck on
  unsigned long now = millis();
  
  if (manualOverrideActive && (now - manualDosingTimeoutMillis > manualOverrideTimeoutMs)) {
    digitalWrite(PIN_PUMP_N, LOW);
    digitalWrite(PIN_PUMP_P, LOW);
    digitalWrite(PIN_PUMP_K, LOW);
    digitalWrite(PIN_PUMP_PH_DOWN, LOW);
    manualOverrideActive = false;
    ws.textAll("{\"type\":\"relay_timeout\"}");
    logHistory("Manual override safety timeout triggered");
  }

  // Handle Timed Valve Overrides
  if (manualInletEndMillis > 0 && now > manualInletEndMillis) {
    manualInletEndMillis = 0;
    digitalWrite(PIN_VALVE_INLET, LOW); // OPEN (Restore to NO state)
    sendUpdates();
    logHistory("Timed Inlet Override Finished");
  }

  if (manualDrainEndMillis > 0 && now > manualDrainEndMillis) {
    manualDrainEndMillis = 0;
    digitalWrite(PIN_VALVE_DRAIN, LOW); // CLOSE
    sendUpdates();
    logHistory("Timed Drain Override Finished");
  }

  // Industrial Drift Failsafe: Ensures a leaky tank won't empty a 5-gallon jug of nutrients
  if (isDosing && (millis() - failsafeStartTime > (failsafeLockoutMaxHrs * 3600000.0))) {
    setState(STATE_FAILSAFE_LOCK);
    isDosing = false;
    pumpActive = false; // Kill queue
    digitalWrite(PIN_PUMP_N, LOW);
    digitalWrite(PIN_PUMP_P, LOW);
    digitalWrite(PIN_PUMP_K, LOW);
    digitalWrite(PIN_PUMP_PH_DOWN, LOW);
    digitalWrite(PIN_VALVE_INLET, HIGH); 
    digitalWrite(PIN_VALVE_DRAIN, HIGH); 
    logHistory("CRITICAL: 6-Hour drift failsafe triggered. Emergency drain.");
    triggerWebhookAlert("CRITICAL HYDRO DISASTER: 6-Hour drift failsafe triggered! System locked and hardware frozen!");
  }

  // State Machine Logic
  unsigned long elapsed = millis() - stateStartTime;
  
  switch(currentState) {
    case STATE_SETUP_NEEDED:
      break;

    case STATE_STABILIZE:
      if (elapsed > stabilizationTimeMin * 60000.0) {
        if (targetEC == 0 || targetPH == 0) {
          setState(STATE_BASELINE);
        } else {
          setState(STATE_MAINTENANCE);
        }
      }
      break;

    case STATE_BASELINE:
      targetEC = currentEC;
      targetPH = currentPH;
      saveConfig();
      setState(STATE_MAINTENANCE);
      break;

    case STATE_MAINTENANCE:
      runMaintenanceDosing(); // Dispatches the queue entirely asynchronously
      
      if (millis() > refreshCycleDays * 86400000.0) { 
        setState(STATE_REFRESH_DRAIN);
      }
      break;

    case STATE_REFRESH_DRAIN:
      digitalWrite(PIN_VALVE_INLET, HIGH); 
      digitalWrite(PIN_VALVE_DRAIN, HIGH); 
      if (elapsed > drainTimeMin * 60000.0) {
        digitalWrite(PIN_VALVE_DRAIN, LOW);
        setState(STATE_REFRESH_FILL);
      }
      break;

    case STATE_REFRESH_FILL:
      digitalWrite(PIN_VALVE_INLET, LOW); 
      if (elapsed > fillTimeMin * 60000.0) {
        digitalWrite(PIN_VALVE_INLET, HIGH); 
        setState(STATE_REFRESH_DOSE);
      }
      break;

    case STATE_REFRESH_DOSE:
      if (!isDosing) {
          startDosingSequence(baselineDoseN_ml, baselineDoseP_ml, baselineDoseK_ml, 0);
          logHistory("Baseline Refresh dosing started.");
      }
      break;

    case STATE_FAILSAFE_LOCK:
      break;
  }
}
