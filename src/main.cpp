
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFi.h>
#include <DHT.h>
#include <PubSubClient.h>

// ---------------- PIN CONFIGURATION ----------------

#define DHTPIN 4
#define DHTTYPE DHT22

#define STATUS_LED_PIN 2
#define BUTTON_PIN 18
#define ADC_PIN 34

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_RESET -1

// ---------------- THRESHOLDS ----------------

#define TEMP_LIMIT 35.0
#define HUMIDITY_LIMIT 70.0

const float TEMP_CALIBRATION_OFFSET = 0.0;
const float HUMIDITY_CALIBRATION_OFFSET = 0.0;

// ---------------- OBJECTS ----------------

DHT dht(DHTPIN, DHTTYPE);

Adafruit_SSD1306 display(
    SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET
);

bool oledReady = false;

// ---------------- WIFI AND MQTT ----------------

const char* ssid = "Wokwi-GUEST";
const char* password = "";

const char* mqtt_server = "broker.hivemq.com";
const int mqtt_port = 1883;

const char* mqtt_topic =
    "sumith/esp32/dht22/telemetry";

WiFiClient espClient;
PubSubClient mqtt(espClient);

unsigned long lastWifiAttempt = 0;
unsigned long lastMqttAttempt = 0;

const unsigned long RECONNECT_INTERVAL = 5000;

// ---------------- HARDWARE TIMER ----------------

hw_timer_t *sensorTimer = NULL;

volatile bool sensorReadFlag = false;
volatile uint32_t sensorInterruptCount = 0;

// ---------------- BUTTON INTERRUPT ----------------

volatile bool buttonPressedFlag = false;

uint32_t buttonPressCount = 0;
unsigned long lastButtonPress = 0;

// ---------------- TELEMETRY STRUCTURE ----------------

struct TelemetryRecord {
    uint32_t timestamp;
    float temperature;
    float humidity;
    int adcValue;
    uint32_t buttonCount;
};

// ---------------- TELEMETRY RING BUFFER ----------------

const int BUFFER_SIZE = 10;

TelemetryRecord telemetryBuffer[BUFFER_SIZE];

int bufferHead = 0;
int bufferTail = 0;
int bufferCount = 0;

uint32_t droppedRecords = 0;

// Store a new reading in the buffer
void storeTelemetry(TelemetryRecord record) {

    if (bufferCount == BUFFER_SIZE) {

        // Remove oldest record if buffer is full
        bufferTail = (bufferTail + 1) % BUFFER_SIZE;

        bufferCount--;
        droppedRecords++;
    }

    telemetryBuffer[bufferHead] = record;

    bufferHead = (bufferHead + 1) % BUFFER_SIZE;

    bufferCount++;
}

// ---------------- INTERRUPT FUNCTIONS ----------------

void ARDUINO_ISR_ATTR onSensorTimer() {

    sensorReadFlag = true;
    sensorInterruptCount = sensorInterruptCount + 1;
}

void ARDUINO_ISR_ATTR onButtonPress() {

    buttonPressedFlag = true;
}

// ---------------- OLED INITIALIZATION ----------------

void initializeOLED() {

    Wire.begin(21, 22);

    Serial.println("Scanning I2C devices...");

    for (byte address = 1; address < 127; address++) {

        Wire.beginTransmission(address);

        if (Wire.endTransmission() == 0) {

            Serial.print("I2C device found at 0x");
            Serial.println(address, HEX);
        }
    }

    if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {

        oledReady = true;

        display.clearDisplay();
        display.setTextSize(1);
        display.setTextColor(SSD1306_WHITE);
        display.setCursor(0, 0);

        display.println("ESP32 IoT Monitor");
        display.println("OLED Initialized");

        display.display();

        Serial.println("OLED Initialized!");
    }
    else {

        oledReady = false;

        Serial.println("OLED initialization failed!");
    }
}

// ---------------- WIFI INITIALIZATION ----------------

void initializeWiFi() {

    WiFi.mode(WIFI_STA);

    Serial.println("Starting WiFi connection...");

    WiFi.begin(ssid, password, 6);

    lastWifiAttempt = millis();
}
// ---------------- MQTT CONNECTION DIAGNOSTIC ----------------

void testMQTTConnection()
{
    Serial.println();
    Serial.println("===== MQTT CONNECTION TEST =====");

    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.println("WiFi is not connected!");
        return;
    }

    Serial.println("WiFi Connected!");

    Serial.print("ESP32 IP: ");
    Serial.println(WiFi.localIP());

    Serial.print("Gateway IP: ");
    Serial.println(WiFi.gatewayIP());

    Serial.print("DNS Server: ");
    Serial.println(WiFi.dnsIP());

    IPAddress brokerIP;

    Serial.println("Resolving HiveMQ hostname...");

    IPAddress testIP;

Serial.println("Testing Google DNS...");

if (WiFi.hostByName("google.com", testIP) == 1)
{
    Serial.print("Google IP: ");
    Serial.println(testIP);
}
else
{
    Serial.println("Google DNS also failed!");
}
    int result = WiFi.hostByName(mqtt_server, brokerIP);

    if (result != 1 || brokerIP == IPAddress(0, 0, 0, 0))
    {
        Serial.println("DNS RESOLUTION FAILED!");
        Serial.println("HiveMQ hostname could not be resolved.");
        return;
    }

    Serial.print("HiveMQ IP: ");
    Serial.println(brokerIP);

    WiFiClient testClient;

    Serial.println("Testing TCP connection...");

    if (testClient.connect(brokerIP, mqtt_port))
    {
        Serial.println("TCP CONNECTION SUCCESSFUL!");
        testClient.stop();
    }
    else
    {
        Serial.println("TCP CONNECTION FAILED!");
    }

    Serial.println("===== TEST COMPLETED =====");
}

// ---------------- NETWORK RECONNECTION ----------------

void maintainNetwork() {

    // Retry WiFi without blocking sensor monitoring
    if (WiFi.status() != WL_CONNECTED) {

        if (millis() - lastWifiAttempt >= RECONNECT_INTERVAL) {

            lastWifiAttempt = millis();

            Serial.println("Retrying WiFi...");

            WiFi.begin(ssid, password, 6);
        }

        return;
    }

    // Connect MQTT when WiFi is available
    if (!mqtt.connected()) {

        if (millis() - lastMqttAttempt >= RECONNECT_INTERVAL) {

            lastMqttAttempt = millis();

            String clientId =
                "ESP32Client-" +
                String((uint32_t)(ESP.getEfuseMac() >> 32), HEX);

            Serial.println("Connecting to MQTT...");

            if (mqtt.connect(clientId.c_str())) {

                Serial.println("MQTT Connected!");
            }
            else {

                Serial.print("MQTT connection failed: ");
                Serial.println(mqtt.state());
            }
        }
    }

    mqtt.loop();
}

// ---------------- MQTT BUFFER PUBLISHING ----------------

void publishQueuedTelemetry() {

    if (!mqtt.connected() || bufferCount == 0) {
        return;
    }

    TelemetryRecord record = telemetryBuffer[bufferTail];

    char payload[160];

    snprintf(
        payload,
        sizeof(payload),
        "{\"timestamp\":%lu,\"temperature\":%.2f,"
        "\"humidity\":%.2f,\"adc\":%d,\"button_count\":%lu}",
        (unsigned long)record.timestamp,
        record.temperature,
        record.humidity,
        record.adcValue,
        (unsigned long)record.buttonCount
    );

    unsigned long publishStart = micros();

    bool success = mqtt.publish(mqtt_topic, payload);

    unsigned long publishTime = micros() - publishStart;

    Serial.print("MQTT Publish Time: ");
    Serial.print(publishTime);
    Serial.println(" us");

    if (success) {

        Serial.println("MQTT Published Successfully!");
        Serial.println(payload);

        // Remove record only after successful publishing
        bufferTail = (bufferTail + 1) % BUFFER_SIZE;

        bufferCount--;
    }
    else {

        Serial.println("MQTT Publish Failed!");
    }
}

// ---------------- OLED UPDATE ----------------

void updateOLED(
    float temperature,
    float humidity,
    int adcValue
) {

    if (!oledReady) {
        return;
    }

    display.clearDisplay();

    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0, 0);

    display.println("ESP32 IoT Monitor");

    display.print("Temp: ");
    display.print(temperature, 1);
    display.println(" C");

    display.print("Humidity: ");
    display.print(humidity, 1);
    display.println(" %");

    display.print("ADC: ");
    display.println(adcValue);

    display.print("MQTT: ");
    display.println(mqtt.connected() ? "Connected" : "Offline");

    display.print("Button: ");
    display.println(buttonPressCount);

    display.print("Buffer: ");
    display.println(bufferCount);

    if (temperature >= TEMP_LIMIT ||
        humidity >= HUMIDITY_LIMIT) {

        display.println("WARNING: LIMIT EXCEEDED");
    }
    else {

        display.println("Environment NORMAL");
    }

    display.display();
}

// ---------------- SETUP ----------------

void setup() {

    Serial.begin(115200);

    delay(200);

    // One LED only: GPIO2
    pinMode(STATUS_LED_PIN, OUTPUT);
    digitalWrite(STATUS_LED_PIN, LOW);

    // ADC configuration
    analogReadResolution(12);

    Serial.println("ADC Initialized!");

    // OLED
    initializeOLED();

    // DHT22
    dht.begin();

    Serial.println("DHT22 Initialized!");

    // Push button interrupt
    pinMode(BUTTON_PIN, INPUT_PULLUP);

    attachInterrupt(
        digitalPinToInterrupt(BUTTON_PIN),
        onButtonPress,
        FALLING
    );

    Serial.println("External Interrupt Initialized!");

    // Hardware timer: 2-second interval
    sensorTimer = timerBegin(1000000);

    timerAttachInterrupt(
        sensorTimer,
        &onSensorTimer
    );

    timerAlarm(
        sensorTimer,
        2000000,
        true,
        0
    );

    Serial.println("Hardware Timer Initialized!");

    // MQTT configuration
    mqtt.setServer(mqtt_server, mqtt_port);

    // Start WiFi without waiting initially
    initializeWiFi();

    // Wait up to 15 seconds for WiFi
    unsigned long wifiStartTime = millis();

    while (WiFi.status() != WL_CONNECTED &&
           millis() - wifiStartTime < 15000) {

        delay(250);
    }

    // Run MQTT network diagnostic
    if (WiFi.status() == WL_CONNECTED) {

        Serial.println("WiFi Connected!");

        testMQTTConnection();
    }
    else {

        Serial.println("WiFi connection timeout!");
    }

    Serial.println("----------------------------");
    Serial.println("ESP32 IoT Monitoring System");
    Serial.println("System Started");
    Serial.println("----------------------------");
}

// ---------------- MAIN LOOP ----------------

void loop() {

    // Network service
    maintainNetwork();

    // GPIO2 indicates MQTT connection
    digitalWrite(
        STATUS_LED_PIN,
        mqtt.connected() ? HIGH : LOW
    );

    // Process button event
    bool buttonEvent = false;

    noInterrupts();

    if (buttonPressedFlag) {

        buttonPressedFlag = false;
        buttonEvent = true;
    }

    interrupts();

    unsigned long currentTime = millis();

    if (buttonEvent &&
        currentTime - lastButtonPress >= 200) {

        lastButtonPress = currentTime;

        buttonPressCount++;

        Serial.print("Button Press Count: ");
        Serial.println(buttonPressCount);
    }

    // Check hardware timer flag
    bool readSensor = false;

    noInterrupts();

    if (sensorReadFlag) {

        sensorReadFlag = false;
        readSensor = true;
    }

    interrupts();

    // Read sensor only when timer requests it
    if (readSensor) {

        uint32_t interruptCount;

        noInterrupts();
        interruptCount = sensorInterruptCount;
        interrupts();

        Serial.println();
        Serial.println("===== SENSOR DATA =====");

        Serial.print("Timer Interrupt Count: ");
        Serial.println(interruptCount);

        // ADC reading
        int adcValue = analogRead(ADC_PIN);

        Serial.print("ADC Value: ");
        Serial.println(adcValue);

        // Measure sensor acquisition time
        unsigned long acquisitionStart = micros();

        float temperature = dht.readTemperature();
        float humidity = dht.readHumidity();

        unsigned long acquisitionTime =
            micros() - acquisitionStart;

        Serial.print("Sensor Acquisition Time: ");
        Serial.print(acquisitionTime);
        Serial.println(" us");

        // Check sensor validity
        if (isnan(temperature) || isnan(humidity)) {

            Serial.println("DHT22 reading failed!");

            return;
        }

        // Apply configurable calibration offsets
        temperature += TEMP_CALIBRATION_OFFSET;
        humidity += HUMIDITY_CALIBRATION_OFFSET;

        Serial.print("Temperature: ");
        Serial.print(temperature);
        Serial.println(" C");

        Serial.print("Humidity: ");
        Serial.print(humidity);
        Serial.println(" %");

        // Environmental warning
        bool warning =
            temperature >= TEMP_LIMIT ||
            humidity >= HUMIDITY_LIMIT;

        if (warning) {

            Serial.println(
                "WARNING: Environmental limit exceeded!"
            );
        }
        else {

            Serial.println(
                "Environmental conditions NORMAL."
            );
        }

        // Update OLED
        updateOLED(
            temperature,
            humidity,
            adcValue
        );

        // Create telemetry record
        TelemetryRecord newRecord;

        newRecord.timestamp = millis();
        newRecord.temperature = temperature;
        newRecord.humidity = humidity;
        newRecord.adcValue = adcValue;
        newRecord.buttonCount = buttonPressCount;

        // Store record before attempting MQTT
        storeTelemetry(newRecord);

        Serial.print("Buffered Records: ");
        Serial.println(bufferCount);

        Serial.print("Dropped Records: ");
        Serial.println(droppedRecords);
    }

    // Send buffered records whenever MQTT is available
    publishQueuedTelemetry();

    delay(1);
}
