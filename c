
#include <Arduino.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <esp_system.h>

// =====================================================
// 1. LCD CONFIGURATION
// =====================================================

LiquidCrystal_I2C lcd(0x27, 16, 2);

// =====================================================
// 2. ESP32 GPIO CONFIGURATION
// =====================================================

#define VOLTAGE_PIN   34
#define CURRENT_PIN   35

#define RELAY_PIN     26
#define BUZZER_PIN    27

#define RED_LED       18
#define GREEN_LED     19

#define RESET_BUTTON  25

// Active LOW relay module
#define RELAY_ON      LOW
#define RELAY_OFF     HIGH

// =====================================================
// 3. PROTECTION THRESHOLDS
// =====================================================

// Voltage
const float V_LOW = 180.0;
const float V_LOW_RECOVERY = 190.0;

const float V_HIGH = 250.0;
const float V_HIGH_RECOVERY = 245.0;

// Current
const float I_HIGH = 2.0;
const float I_RECOVERY = 1.8;

// Simulated sensor ranges
const float MAX_VOLTAGE = 300.0;
const float MAX_CURRENT = 5.0;

// =====================================================
// 4. NON-BLOCKING TIMERS
// =====================================================

const unsigned long SAMPLE_INTERVAL = 50;
const unsigned long FAULT_DEBOUNCE = 500;
const unsigned long RECOVERY_TIME = 5000;
const unsigned long STARTUP_TIME = 1000;
const unsigned long LCD_INTERVAL = 500;
const unsigned long SERIAL_INTERVAL = 1000;
const unsigned long BUTTON_DEBOUNCE = 50;

// =====================================================
// 4A. MQTT TELEMETRY (WOKWI SIMULATION ONLY)
// =====================================================

const char* WIFI_SSID = "Wokwi-GUEST";
const char* MQTT_HOST = "broker.hivemq.com";
const uint16_t MQTT_PORT = 1883;
const char* MQTT_TOPIC =
    "protection-relay/83abfebf627b4be08b6311f2769bcc59/telemetry";

const unsigned long MQTT_RECONNECT_INTERVAL = 5000;

WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);

unsigned long lastMQTTAttempt = 0;
unsigned long lastMQTTPublish = 0;
wl_status_t previousWiFiStatus = WL_IDLE_STATUS;

// =====================================================
// 5. ADC CONFIGURATION
// =====================================================

const int ADC_MAX = 4095;

const float VOLTAGE_SCALE =
    MAX_VOLTAGE / ADC_MAX;

const float CURRENT_SCALE =
    MAX_CURRENT / ADC_MAX;

// =====================================================
// 6. FILTER CONFIGURATION
// =====================================================

const int FILTER_SIZE = 5;

int voltageBuffer[FILTER_SIZE] = {0};
int currentBuffer[FILTER_SIZE] = {0};

int bufferIndex = 0;
int bufferCount = 0;

// =====================================================
// 7. SYSTEM STATES
// =====================================================

enum SystemState {
    STARTUP,
    NORMAL,
    FAULT,
    RECOVERY
};

enum FaultType {
    NO_FAULT,
    UNDER_VOLTAGE,
    OVER_VOLTAGE,
    OVER_CURRENT
};

SystemState systemState = STARTUP;

FaultType activeFault = NO_FAULT;
FaultType candidateFault = NO_FAULT;

// =====================================================
// 8. GLOBAL VARIABLES
// =====================================================

float voltage = 0.0;
float current = 0.0;

int voltageADC = 0;
int currentADC = 0;

unsigned long lastSampleTime = 0;
unsigned long lastLCDTime = 0;
unsigned long lastSerialTime = 0;

unsigned long stateStartTime = 0;
unsigned long faultCandidateStart = 0;
unsigned long recoveryStartTime = 0;

bool faultCandidateActive = false;
bool relayConnected = false;

// Button debounce
bool buttonLastReading = HIGH;
bool buttonStableState = HIGH;

unsigned long buttonChangeTime = 0;

// =====================================================
// 9. EVENT LOGGING
// =====================================================

void logEvent(const char* message) {

    Serial.print("[EVENT] ");
    Serial.print(millis());
    Serial.print(" ms : ");
    Serial.println(message);
}

// =====================================================
// 10. FAULT NAMES
// =====================================================

const char* getFaultName(FaultType fault) {

    switch (fault) {

        case UNDER_VOLTAGE:
            return "UNDERVOLTAGE";

        case OVER_VOLTAGE:
            return "OVERVOLTAGE";

        case OVER_CURRENT:
            return "OVERCURRENT";

        default:
            return "NO FAULT";
    }
}

// =====================================================
// 11. STATE NAMES
// =====================================================

const char* getStateName(SystemState state) {

    switch (state) {

        case STARTUP:
            return "STARTUP";

        case NORMAL:
            return "NORMAL";

        case FAULT:
            return "FAULT";

        case RECOVERY:
            return "RECOVERY";

        default:
            return "UNKNOWN";
    }
}

// =====================================================
// 12. STATE TRANSITIONS
// =====================================================

void changeState(SystemState newState) {

    if (systemState == newState) {
        return;
    }

    Serial.print("[STATE] ");
    Serial.print(getStateName(systemState));
    Serial.print(" -> ");
    Serial.println(getStateName(newState));

    systemState = newState;
    stateStartTime = millis();
}

// =====================================================
// 13. RELAY CONTROL
// =====================================================

void disconnectRelay() {

    digitalWrite(RELAY_PIN, RELAY_OFF);

    relayConnected = false;
}

void connectRelay() {

    digitalWrite(RELAY_PIN, RELAY_ON);

    relayConnected = true;
}

// =====================================================
// 14. MEDIAN FILTER
// =====================================================

int getMedian(int* buffer, int count) {

    int values[FILTER_SIZE];

    for (int i = 0; i < count; i++) {
        values[i] = buffer[i];
    }

    // Insertion sort
    for (int i = 1; i < count; i++) {

        int key = values[i];
        int j = i - 1;

        while (j >= 0 && values[j] > key) {

            values[j + 1] = values[j];
            j--;
        }

        values[j + 1] = key;
    }

    if (count % 2 == 0) {

        return (
            values[count / 2 - 1] +
            values[count / 2]
        ) / 2;
    }

    return values[count / 2];
}

// =====================================================
// 15. SENSOR INITIALIZATION
// =====================================================

void initializeSensors() {

    voltageADC = analogRead(VOLTAGE_PIN);
    currentADC = analogRead(CURRENT_PIN);

    for (int i = 0; i < FILTER_SIZE; i++) {

        voltageBuffer[i] = voltageADC;
        currentBuffer[i] = currentADC;
    }

    bufferCount = FILTER_SIZE;
    bufferIndex = 0;

    voltage = voltageADC * VOLTAGE_SCALE;
    current = currentADC * CURRENT_SCALE;
}

// =====================================================
// 16. SENSOR READING AND FILTERING
// =====================================================

void readSensors() {

    unsigned long now = millis();

    if (now - lastSampleTime < SAMPLE_INTERVAL) {
        return;
    }

    lastSampleTime = now;

    int newVoltageADC = analogRead(VOLTAGE_PIN);
    int newCurrentADC = analogRead(CURRENT_PIN);

    // Store new readings
    voltageBuffer[bufferIndex] = newVoltageADC;
    currentBuffer[bufferIndex] = newCurrentADC;

    bufferIndex++;

    if (bufferIndex >= FILTER_SIZE) {
        bufferIndex = 0;
    }

    if (bufferCount < FILTER_SIZE) {
        bufferCount++;
    }

    // Median filtering
    voltageADC = getMedian(
        voltageBuffer,
        bufferCount
    );

    currentADC = getMedian(
        currentBuffer,
        bufferCount
    );

    // Convert ADC values into engineering units
    voltage = voltageADC * VOLTAGE_SCALE;
    current = currentADC * CURRENT_SCALE;
}

// =====================================================
// 17. SENSOR VALIDATION
// =====================================================

bool sensorsReady() {

    return (
        bufferCount == FILTER_SIZE &&
        voltageADC >= 0 &&
        voltageADC <= ADC_MAX &&
        currentADC >= 0 &&
        currentADC <= ADC_MAX &&
        voltage >= 0.0 &&
        voltage <= MAX_VOLTAGE &&
        current >= 0.0 &&
        current <= MAX_CURRENT
    );
}

// =====================================================
// 18. PROTECTION DETECTION
// =====================================================

FaultType checkProtection() {

    if (!sensorsReady()) {
        return NO_FAULT;
    }

    // Undervoltage
    if (voltage < V_LOW) {
        return UNDER_VOLTAGE;
    }

    // Overvoltage
    if (voltage > V_HIGH) {
        return OVER_VOLTAGE;
    }

    // Overcurrent
    if (current > I_HIGH) {
        return OVER_CURRENT;
    }

    return NO_FAULT;
}

// =====================================================
// 19. HYSTERESIS RECOVERY CHECK
// =====================================================

bool isFaultCleared() {

    switch (activeFault) {

        case UNDER_VOLTAGE:

            return voltage >= V_LOW_RECOVERY;

        case OVER_VOLTAGE:

            return voltage <= V_HIGH_RECOVERY;

        case OVER_CURRENT:

            return current <= I_RECOVERY;

        default:

            return false;
    }
}

// =====================================================
// 20. ENTER FAULT
// =====================================================

void enterFault(FaultType fault) {

    activeFault = fault;

    faultCandidateActive = false;
    candidateFault = NO_FAULT;

    disconnectRelay();

    changeState(FAULT);

    Serial.print("[FAULT] ");
    Serial.println(getFaultName(fault));

    Serial.println("[RELAY] DISCONNECTED");

    logEvent("Protection activated");
}

// =====================================================
// 21. START RECOVERY
// =====================================================

void startRecovery() {

    disconnectRelay();

    recoveryStartTime = millis();

    changeState(RECOVERY);

    logEvent("Safe recovery sequence started");
}

// =====================================================
// 22. STARTUP VALIDATION
// =====================================================

void handleStartupState() {

    disconnectRelay();

    if (!sensorsReady()) {
        return;
    }

    if (millis() - stateStartTime < STARTUP_TIME) {
        return;
    }

    FaultType fault = checkProtection();

    if (fault != NO_FAULT) {

        enterFault(fault);

        return;
    }

    activeFault = NO_FAULT;

    logEvent("Startup sensor validation successful");

    startRecovery();
}

// =====================================================
// 23. NORMAL OPERATION
// =====================================================

void handleNormalState() {

    FaultType detectedFault = checkProtection();

    if (detectedFault == NO_FAULT) {

        faultCandidateActive = false;
        candidateFault = NO_FAULT;

        connectRelay();

        return;
    }

    // Start or restart fault debounce
    if (
        !faultCandidateActive ||
        candidateFault != detectedFault
    ) {

        candidateFault = detectedFault;

        faultCandidateStart = millis();

        faultCandidateActive = true;

        return;
    }

    // Confirm persistent fault
    if (
        millis() - faultCandidateStart >=
        FAULT_DEBOUNCE
    ) {

        enterFault(detectedFault);
    }
}

// =====================================================
// 24. FAULT OPERATION
// =====================================================

void handleFaultState() {

    disconnectRelay();

    FaultType detectedFault = checkProtection();

    // Detect a different fault while already disconnected
    if (detectedFault != NO_FAULT) {

        if (detectedFault != activeFault) {

            activeFault = detectedFault;

            Serial.print("[FAULT] Updated: ");
            Serial.println(getFaultName(activeFault));

            logEvent("Different fault detected");
        }

        return;
    }

    // Original fault must also pass hysteresis recovery
    if (isFaultCleared()) {

        logEvent("Original fault cleared");

        startRecovery();
    }
}

// =====================================================
// 25. RECOVERY OPERATION
// =====================================================

void handleRecoveryState() {

    disconnectRelay();

    FaultType detectedFault = checkProtection();

    // Any new protection fault cancels recovery
    if (detectedFault != NO_FAULT) {

        enterFault(detectedFault);

        logEvent("Recovery cancelled by new fault");

        return;
    }

    // Original fault must remain beyond its
    // recovery threshold
    if (!isFaultCleared() && activeFault != NO_FAULT) {

        changeState(FAULT);

        logEvent("Recovery cancelled: fault returned");

        return;
    }

    unsigned long elapsed =
        millis() - recoveryStartTime;

    if (elapsed >= RECOVERY_TIME) {

        activeFault = NO_FAULT;

        faultCandidateActive = false;
        candidateFault = NO_FAULT;

        connectRelay();

        changeState(NORMAL);

        logEvent("Recovery completed");

        Serial.println("[RELAY] CONNECTED");
    }
}

// =====================================================
// 26. MAIN STATE MACHINE
// =====================================================

void updateStateMachine() {

    switch (systemState) {

        case STARTUP:

            handleStartupState();

            break;

        case NORMAL:

            handleNormalState();

            break;

        case FAULT:

            handleFaultState();

            break;

        case RECOVERY:

            handleRecoveryState();

            break;
    }
}

// =====================================================
// 27. LED AND BUZZER CONTROL
// =====================================================


void updateIndicators() {

    static bool buzzerActive = false;

    if (systemState == NORMAL) {

        digitalWrite(GREEN_LED, HIGH);
        digitalWrite(RED_LED, LOW);

        if (buzzerActive) {
            noTone(BUZZER_PIN);
            buzzerActive = false;
        }
    }

    else if (systemState == FAULT) {

        digitalWrite(GREEN_LED, LOW);
        digitalWrite(RED_LED, HIGH);

        if (!buzzerActive) {
            tone(BUZZER_PIN, 2000);
            buzzerActive = true;
        }
    }

    else {

        digitalWrite(GREEN_LED, LOW);
        digitalWrite(RED_LED, HIGH);

        if (buzzerActive) {
            noTone(BUZZER_PIN);
            buzzerActive = false;
        }
    }
}


// =====================================================
// 28. LCD LINE DISPLAY
// =====================================================

void printLCDLine(int row, const char* message) {

    char line[17];

    snprintf(line, sizeof(line), "%-16.16s", message);

    lcd.setCursor(0, row);
    lcd.print(line);
}

// =====================================================
// 29. LCD UPDATE
// =====================================================

void updateLCD() {

    unsigned long now = millis();

    if (now - lastLCDTime < LCD_INTERVAL) {
        return;
    }

    lastLCDTime = now;

    char line1[17];

    snprintf(
        line1,
        sizeof(line1),
        "V:%5.1f I:%4.2f",
        voltage,
        current
    );

    printLCDLine(0, line1);

    char line2[17];

    if (systemState == STARTUP) {

        snprintf(line2, sizeof(line2), "INITIALIZING");
    }

    else if (systemState == NORMAL) {

        snprintf(line2, sizeof(line2), "SYSTEM: NORMAL");
    }

    else if (systemState == FAULT) {

        snprintf(
            line2,
            sizeof(line2),
            "%.16s",
            getFaultName(activeFault)
        );
    }

    else {

        unsigned long elapsed =
            now - recoveryStartTime;

        unsigned long remaining =
            elapsed >= RECOVERY_TIME
            ? 0
            : (RECOVERY_TIME - elapsed + 999) / 1000;

        snprintf(
            line2,
            sizeof(line2),
            "RECOVERY: %lu SEC",
            remaining
        );
    }

    printLCDLine(1, line2);
}

// =====================================================
// 30. SERIAL MONITOR
// =====================================================

void printMeasurements() {

    unsigned long now = millis();

    if (now - lastSerialTime < SERIAL_INTERVAL) {
        return;
    }

    lastSerialTime = now;

    Serial.print("[SENSOR] Voltage: ");
    Serial.print(voltage, 2);

    Serial.print(" V | Current: ");
    Serial.print(current, 2);

    Serial.print(" A | State: ");
    Serial.print(getStateName(systemState));

    Serial.print(" | Relay: ");

    Serial.println(
        relayConnected ? "CONNECTED" : "DISCONNECTED"
    );
}

// =====================================================
// 30A. OPTIONAL MQTT TELEMETRY
// =====================================================

void updateMQTT() {

    if (mqttClient.connected()) {
        mqttClient.loop();
    }

    wl_status_t wifiStatus = WiFi.status();

    if (wifiStatus != previousWiFiStatus) {
        previousWiFiStatus = wifiStatus;
        Serial.print("[WiFi] Status changed: ");
        Serial.println((int)wifiStatus);

        if (wifiStatus == WL_CONNECTED) {
            Serial.print("[WiFi] Connected, IP: ");
            Serial.println(WiFi.localIP());
        }
    }

    if (!mqttClient.connected()) {

        if (wifiStatus != WL_CONNECTED) {
            return;
        }

        unsigned long now = millis();

        if (now - lastMQTTAttempt < MQTT_RECONNECT_INTERVAL) {
            return;
        }

        lastMQTTAttempt = now;

        char clientId[32];
        snprintf(
            clientId,
            sizeof(clientId),
            "relay-%08lx",
            (unsigned long)esp_random()
        );

        if (mqttClient.connect(clientId)) {
            Serial.println("[MQTT] Connected to broker");
        }
        else {
            Serial.print("[MQTT] Connection failed, rc=");
            Serial.println(mqttClient.state());
        }

        return;
    }

    unsigned long now = millis();

    if (now - lastMQTTPublish < SERIAL_INTERVAL) {
        return;
    }

    lastMQTTPublish = now;

    char payload[192];
    snprintf(
        payload,
        sizeof(payload),
        "{\"voltage\":%.2f,\"current\":%.2f,\"state\":\"%s\","
        "\"fault\":\"%s\",\"relay\":\"%s\",\"uptime_ms\":%lu}",
        voltage,
        current,
        getStateName(systemState),
        getFaultName(activeFault),
        relayConnected ? "CONNECTED" : "DISCONNECTED",
        now
    );

    if (!mqttClient.publish(MQTT_TOPIC, payload)) {
        Serial.println("[MQTT] Telemetry publish failed");
    }
    else {
        static bool firstPublishLogged = false;

        if (!firstPublishLogged) {
            Serial.print("[MQTT] First telemetry published to ");
            Serial.println(MQTT_TOPIC);
            firstPublishLogged = true;
        }
    }
}

// =====================================================
// 31. MANUAL RESET BUTTON
// =====================================================

void checkResetButton() {

    unsigned long now = millis();

    bool reading = digitalRead(RESET_BUTTON);

    if (reading != buttonLastReading) {

        buttonChangeTime = now;

        buttonLastReading = reading;
    }

    if (now - buttonChangeTime < BUTTON_DEBOUNCE) {
        return;
    }

    if (reading == buttonStableState) {
        return;
    }

    buttonStableState = reading;

    // Button press
    if (buttonStableState == LOW) {

        if (systemState == FAULT) {

            if (
                checkProtection() == NO_FAULT &&
                isFaultCleared()
            ) {

                startRecovery();

                logEvent("Manual recovery requested");
            }

            else {

                Serial.println(
                    "[RESET] Fault condition still active"
                );
            }
        }

        else if (systemState == RECOVERY) {

            if (
                checkProtection() == NO_FAULT &&
                (
                    activeFault == NO_FAULT ||
                    isFaultCleared()
                )
            ) {

                recoveryStartTime = now;

                logEvent("Recovery timer manually restarted");
            }

            else {

                Serial.println(
                    "[RESET] Unsafe condition detected"
                );
            }
        }

        else {

            Serial.println(
                "[RESET] No reset required"
            );
        }
    }
}

// =====================================================
// 32. SETUP
// =====================================================

void setup() {

    Serial.begin(115200);

    mqttClient.setServer(MQTT_HOST, MQTT_PORT);
    mqttClient.setBufferSize(384);
    mqttClient.setSocketTimeout(1);
    mqttClient.setKeepAlive(30);
    wifiClient.setConnectionTimeout(1000);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, "", 6);
    Serial.println("[MQTT] Connecting to Wokwi WiFi");

    // Set safe relay output before normal operation
    digitalWrite(RELAY_PIN, RELAY_OFF);
    pinMode(RELAY_PIN, OUTPUT);

    pinMode(VOLTAGE_PIN, INPUT);
    pinMode(CURRENT_PIN, INPUT);

    pinMode(BUZZER_PIN, OUTPUT);

    pinMode(RED_LED, OUTPUT);
    pinMode(GREEN_LED, OUTPUT);

    pinMode(RESET_BUTTON, INPUT_PULLUP);

    // ESP32 ADC
    analogReadResolution(12);

    analogSetPinAttenuation(
        VOLTAGE_PIN,
        ADC_11db
    );

    analogSetPinAttenuation(
        CURRENT_PIN,
        ADC_11db
    );

    digitalWrite(BUZZER_PIN, LOW);
    digitalWrite(RED_LED, LOW);
    digitalWrite(GREEN_LED, LOW);

    // I2C LCD
    Wire.begin(21, 22);

    lcd.init();
    lcd.backlight();

    printLCDLine(0, "PROTECTION SYS");
    printLCDLine(1, "INITIALIZING");

    // Initialize sensor filter
    initializeSensors();

    lastSampleTime = millis();
    stateStartTime = millis();

    systemState = STARTUP;
    activeFault = NO_FAULT;

    disconnectRelay();

    Serial.println();
    Serial.println("================================");
    Serial.println("ESP32 PROTECTION SYSTEM");
    Serial.println("NON-BLOCKING VERSION");
    Serial.println("================================");

    logEvent("System initialized");

    Serial.println("[SYSTEM] Startup validation started");
}

// =====================================================
// 33. MAIN LOOP
// =====================================================

void loop() {

    // 1. Read and filter sensors
    readSensors();

    // 2. Update protection state machine
    updateStateMachine();

    // 3. Update LEDs and buzzer
    updateIndicators();

    // 4. Update LCD
    updateLCD();

    // 5. Check reset button
    checkResetButton();

    // 6. Serial monitoring
    printMeasurements();

    // 7. Optional telemetry; protection logic does not depend on MQTT.
    updateMQTT();
}
