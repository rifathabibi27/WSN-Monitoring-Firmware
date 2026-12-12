//  NODE A FIRMWARE: Wi-Fi + HTTP Communication
//  LIBRARY
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Adafruit_ADS1X15.h>
#include <BH1750.h>
#include <esp_task_wdt.h>
using namespace std;
//  KONFIGURASI WI-FI
const char* ssid = "UNTIRTA";
const char* password = "untirtajawara";
//  KONFIGURASI FIREBASE
#define FIREBASE_HOST "jte-iot-monitoring-default-rtdb.asia-southeast1.firebasedatabase.app"
//  KONFIGURASI MASTER
//  IP Master diperoleh dari Firebase Registry: /Network/Master/ip
//  Firebase hanya digunakan sebagai discovery/control-plane.
//  Pengiriman sensor tetap menggunakan HTTP langsung ke Master.
IPAddress masterIP;
uint16_t masterPort = 80;
bool masterFound = false;
//  KONSTANTA SISTEM
#define NODE_ID                 1
#define NUM_SENSOR              6
#define NUM_ADC_SAMPLE          20
#define SEND_INTERVAL           10000
#define ADC_LSB                 0.0001875f
//  RECOVERY / WATCHDOG
const unsigned long WIFI_RECONNECT_INTERVAL = 5000;
const unsigned long WIFI_CONNECT_TIMEOUT = 15000;
const unsigned long MASTER_DISCOVERY_RETRY_INTERVAL = 5000;
const unsigned long MASTER_REGISTRY_REFRESH_INTERVAL = 30000;
const unsigned long HTTP_CONNECT_TIMEOUT = 3000;
const unsigned long HTTP_REQUEST_TIMEOUT = 3000;
const unsigned long TASK_WDT_TIMEOUT_MS = 15000;
const uint8_t MAX_CONSECUTIVE_HTTP_FAILURES = 3;
bool wifiRecoveryActive = false;
unsigned long wifiDisconnectStartedAt = 0;
unsigned long lastWiFiReconnectAttempt = 0;
unsigned long lastMasterDiscoveryAttempt = 0;
unsigned long lastMasterRegistryRefresh = 0;
uint8_t consecutiveHttpFailures = 0;
bool firebaseRecoveryPending = false;
const float K = 200.0f;
const float CF[NUM_SENSOR] = {1.8192f, 1.4448f, 1.4697f, 2.5243f, 4.7203f, 1.7960f};
//  KALIBRASI SENSOR CAHAYA
const float LIGHT_MULTIPLIER[NUM_SENSOR] = {1.474, 1.258, 1.229, 1.147, 1.098, 1.075};
//  PIN LED GP2Y
const uint8_t LED_PIN[NUM_SENSOR] = {13, 14, 27, 26, 25, 33};
//  STRUKTUR DATA
typedef struct {
    uint8_t nodeId;
    float debu[NUM_SENSOR];
    float cahaya[NUM_SENSOR];
} SensorPacket;
SensorPacket packet;
//  OBJECT SENSOR
Adafruit_ADS1115 ads1;
Adafruit_ADS1115 ads2;
BH1750 lightMeter;
//  VARIABEL PEMBACAAN SENSOR
float dustVoltage[NUM_SENSOR];
float dustPM[NUM_SENSOR];
float lightLux[NUM_SENSOR];
//  Semua elemen otomatis bernilai 0
float lastLux[NUM_SENSOR] = {0};
//  TIMER SISTEM
unsigned long previousMillis = 0;
// FIREBASE DISCOVERY TIMEOUT
void initFirebaseDiscovery() {
    Serial.println("[FIREBASE] Discovery client initialized");
    Serial.println("[FIREBASE] Mode       : PUBLIC READ / TEST MODE");
    Serial.println("[FIREBASE] Registry   : /Network/Master");
}
// INISIALISASI WI-FI
void initWiFi() {
    WiFi.mode(WIFI_STA);
    WiFi.setHostname("wsn-node-a");
    Serial.println();
    Serial.println("Menghubungkan ke Wi-Fi...");
    Serial.print("SSID : ");
    Serial.println(ssid);
    WiFi.begin(ssid, password);
    unsigned long wifiStartTime = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - wifiStartTime < WIFI_CONNECT_TIMEOUT) {
        esp_task_wdt_reset();
        delay(250);
        Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("[WI-FI] Node A Terhubung!");
        Serial.print("Node A IP      : ");
        Serial.println(WiFi.localIP());
        Serial.print("Wi-Fi Channel  : ");
        Serial.println(WiFi.channel());
        Serial.print("Wi-Fi RSSI     : ");
        Serial.print(WiFi.RSSI());
        Serial.println(" dBm");
        Serial.print("Master Discovery : ");
        Serial.println("Master Discovery : /Network/Master via Firebase REST");
        wifiRecoveryActive = false;
        masterFound = false;
        consecutiveHttpFailures = 0;
    } else {
        Serial.println("[WI-FI] Gagal terhubung saat startup");
        Serial.println("[RECOVERY] Wi-Fi akan dipulihkan dari loop");
        wifiRecoveryActive = false;
        masterFound = false;
    }
}
//  CONNECTION RECOVERY / WATCHDOG
void initializeWatchdog() {
    esp_task_wdt_config_t wdtConfig = {
        .timeout_ms = TASK_WDT_TIMEOUT_MS,
        .idle_core_mask = (1 << portNUM_PROCESSORS) - 1,
        .trigger_panic = true
    };
    //  ESP32 Arduino core dapat sudah menginisialisasi TWDT.
    //  Cek status dahulu agar tidak memunculkan: "TWDT already initialized".
    esp_err_t status = esp_task_wdt_status(NULL);
    if (status == ESP_ERR_INVALID_STATE) {
        esp_err_t result = esp_task_wdt_init(&wdtConfig);
        if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
            Serial.print("[WDT] Init gagal : ");
            Serial.println(result);
        }
    }
    //  Terapkan timeout production secara konsisten bila TWDT sudah aktif.
    status = esp_task_wdt_reconfigure(&wdtConfig);
    if (status != ESP_OK && status != ESP_ERR_INVALID_STATE) {
        Serial.print("[WDT] Reconfigure gagal : ");
        Serial.println(status);
    }
    //  Pastikan loop() task terdaftar pada TWDT.
    status = esp_task_wdt_status(NULL);
    if (status == ESP_ERR_NOT_FOUND) {
        esp_err_t result = esp_task_wdt_add(NULL);
        if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
            Serial.print("[WDT] Add task gagal : ");
            Serial.println(result);
        }
    }
    esp_task_wdt_reset();
    Serial.println("[WDT] Task Watchdog aktif");
}
void startWiFiRecovery() {
    if (wifiRecoveryActive) {
        return;
    }
    wifiRecoveryActive = true;
    wifiDisconnectStartedAt = millis();
    consecutiveHttpFailures = 0;
    firebaseRecoveryPending = true;
    Serial.println();
    Serial.println("[RECOVERY] Wi-Fi connection lost");
    Serial.println("[RECOVERY] Memulai Wi-Fi recovery...");
    WiFi.disconnect(false, false);
    delay(100);
    esp_task_wdt_reset();
    WiFi.mode(WIFI_STA);
    delay(100);
    esp_task_wdt_reset();
    WiFi.begin(ssid, password);
    lastWiFiReconnectAttempt = millis();
    Serial.println("[RECOVERY] Wi-Fi connection attempt dimulai");
}
void handleWiFiRecovery() {
    esp_task_wdt_reset();
    if (WiFi.status() == WL_CONNECTED) {
        if (wifiRecoveryActive) {
            unsigned long recoveryDuration = millis() - wifiDisconnectStartedAt;
            Serial.println();
            Serial.println("[RECOVERY] Wi-Fi kembali terhubung");
            Serial.print("[RECOVERY] Recovery duration : ");
            Serial.print(recoveryDuration);
            Serial.println(" ms");
            Serial.print("[RECOVERY] IP Address : ");
            Serial.println(WiFi.localIP());
            wifiRecoveryActive = false;
            consecutiveHttpFailures = 0;
            /*Master IP di-cache di RAM tetap valid, tetapi discovery
            Firebase akan dicoba kembali untuk memastikan alamat terbaru.*/
            firebaseRecoveryPending = true;
            masterFound = (masterIP != IPAddress(0, 0, 0, 0));
            Serial.println("[RECOVERY] Firebase discovery diperlukan");
        }
        return;
    }
    if (!wifiRecoveryActive) {
        startWiFiRecovery();
        return;
    }
    if (millis() - lastWiFiReconnectAttempt < WIFI_CONNECT_TIMEOUT) {
        return;
    }
    Serial.println();
    Serial.println("[RECOVERY] Wi-Fi connection attempt timeout");
    Serial.println("[RECOVERY] Menghentikan attempt sebelumnya...");
    WiFi.disconnect(false, false);
    delay(300);
    esp_task_wdt_reset();
    WiFi.mode(WIFI_STA);
    delay(100);
    esp_task_wdt_reset();
    Serial.println("[RECOVERY] Memulai Wi-Fi connection attempt baru...");
    WiFi.begin(ssid, password);
    lastWiFiReconnectAttempt = millis();
    Serial.println("[RECOVERY] Wi-Fi connection attempt dimulai ulang");
}
void handleFirebaseRecovery() {
    if (!firebaseRecoveryPending) {
        return;
    }
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    Serial.println("[RECOVERY] Firebase discovery refresh...");
    lastMasterDiscoveryAttempt = 0;
    firebaseRecoveryPending = false;
    Serial.println("[RECOVERY] Firebase discovery refresh scheduled");
}
bool getFirebaseMasterRegistry(String &response) {
    if (WiFi.status() != WL_CONNECTED) {
        return false;
    }
    WiFiClientSecure client;
    client.setInsecure();
    HTTPClient http;
    String url = String("https://") + FIREBASE_HOST + "/Network/Master.json";
    http.setConnectTimeout(HTTP_CONNECT_TIMEOUT);
    http.setTimeout(HTTP_REQUEST_TIMEOUT);
    Serial.println("[DISCOVERY] HTTPS GET /Network/Master.json");
    if (!http.begin(client, url)) {
        Serial.println("[DISCOVERY] HTTPS begin() gagal");
        return false;
    }
    esp_task_wdt_reset();
    int responseCode = http.GET();
    if (responseCode != HTTP_CODE_OK) {
        Serial.print("[DISCOVERY] HTTP code : ");
        Serial.println(responseCode);
        Serial.print("[DISCOVERY] Error     : ");
        Serial.println(http.errorToString(responseCode));
        http.end();
        esp_task_wdt_reset();
        return false;
    }
    response = http.getString();
    http.end();
    esp_task_wdt_reset();
    response.trim();
    if (response.length() == 0) {
        Serial.println("[DISCOVERY] Response kosong");
        return false;
    }
    return true;
}
bool extractJsonString(const String &json,
    const char *key, String &value) {
        String pattern = "\"" + String(key) + "\":\"";
        int start = json.indexOf(pattern);
        if (start < 0) {
            return false;
        }
        start += pattern.length();
        int end = json.indexOf("\"", start);
        if (end < 0) {
            return false;
        }
        value = json.substring(start, end);
        value.trim();
        return true;
}
bool extractJsonBool(const String &json,
    const char *key, bool &value) {
        String pattern = "\"" + String(key) + "\":";
        int start = json.indexOf(pattern);
        if (start < 0) {
            return false;
        }
        start += pattern.length();
        while (start < (int)json.length() && json[start] == ' ') {
            start++;
        }
        if (json.startsWith("true", start)) {
            value = true;
            return true;
        }
        if (json.startsWith("false", start)) {
            value = false;
            return true;
        }
        return false;
}
bool extractJsonInt(const String &json,
    const char *key, int &value) {
        String pattern ="\"" + String(key) + "\":";
        int start = json.indexOf(pattern);
        if (start < 0) {
            return false;
        }
        start += pattern.length();
        while (start < (int)json.length() && json[start] == ' ') {
            start++;
        }
        int end = start;
        while (end < (int)json.length() && (isDigit(json[end]) || json[end] == '-')) {
            end++;
        }
        if (end == start) {
            return false;
        }
        String number = json.substring(start, end);
        value =number.toInt();
        return true;
}
bool discoverMasterFromFirebase() {
    esp_task_wdt_reset();
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("[DISCOVERY] Wi-Fi Node A belum terhubung");
        return false;
    }
    Serial.println();
    Serial.println("==========================================");
    Serial.println("[DISCOVERY] Mencari Master melalui Firebase...");
    Serial.println("[DISCOVERY] Registry : /Network/Master");
    unsigned long discoveryStart = millis();
    String registryJson;
    if (!getFirebaseMasterRegistry(registryJson)) {
        Serial.println("[DISCOVERY] Gagal membaca registry Master");
        Serial.print("[DISCOVERY] Duration : ");
        Serial.print(millis() - discoveryStart);
        Serial.println(" ms");
        Serial.println("==========================================");
        return false;
    }
    esp_task_wdt_reset();
    Serial.print("[DISCOVERY] Registry JSON : ");
    Serial.println(registryJson);
    //  MASTER IP
    String masterIPString;
    if (!extractJsonString(registryJson, "ip", masterIPString)) {
        Serial.println("[DISCOVERY] IP Master tidak ditemukan");
        return false;
    }
    masterIPString.trim();
    IPAddress resolvedIP;
    if (!resolvedIP.fromString(masterIPString)) {
        Serial.print("[DISCOVERY] IP Master tidak valid : ");
        Serial.println(masterIPString);
        return false;
    }
    //  ONLINE
    bool masterOnline = false;
    if (extractJsonBool(registryJson, "online", masterOnline)) {
        Serial.print("[DISCOVERY] Registry online : ");
        Serial.println(masterOnline ? "true" : "false");
    }
    else {
        Serial.println("[DISCOVERY] Warning online flag tidak ditemukan");
    }
    //  PORT
    int masterPortValue = 80;
    if (extractJsonInt(registryJson, "port", masterPortValue)) {
        if (masterPortValue > 0 && masterPortValue <= 65535) {
            masterPort = (uint16_t)masterPortValue;
        }
        else {
            masterPort = 80;
            Serial.println("[DISCOVERY] Port registry tidak valid, gunakan 80");
        }
    }
    else {
        masterPort = 80;
        Serial.println("[DISCOVERY] Port registry tidak terbaca, gunakan port 80");
    }
    //  SIMPAN HASIL
    masterIP = resolvedIP;
    masterFound = true;
    lastMasterRegistryRefresh = millis();
    esp_task_wdt_reset();
    Serial.println("[DISCOVERY] Master ditemukan!");
    Serial.print("[DISCOVERY] IP Master   : ");
    Serial.println(masterIP);
    Serial.print("[DISCOVERY] Port Master : ");
    Serial.println(masterPort);
    Serial.print("[DISCOVERY] Duration    : ");
    Serial.print(millis() - discoveryStart);
    Serial.println(" ms");
    Serial.println("==========================================");
    return true;
}
/*  Wrapper discovery dengan rate-limit.
Kegagalan Firebase tidak menghapus IP Master yang masih valid di RAM. */
bool recoverMasterDiscovery() {
    if (WiFi.status() != WL_CONNECTED) {
        return masterFound;
    }
    if (millis() - lastMasterDiscoveryAttempt <
        MASTER_DISCOVERY_RETRY_INTERVAL) {
        return masterFound;
    }
    lastMasterDiscoveryAttempt = millis();
    bool discovered = discoverMasterFromFirebase();
    if (!discovered && masterFound) {
        Serial.println("[DISCOVERY] Firebase gagal, gunakan IP Master terakhir yang masih tersimpan di RAM");
        return true;
    }
    return discovered;
}
/*  Refresh periodik registry untuk mengantisipasi DHCP/IP Master berubah.
Tidak menggagalkan pengiriman jika Firebase sedang tidak tersedia. */
void refreshMasterRegistryIfDue() {
    if (!masterFound) {
        return;
    }
    if (millis() - lastMasterRegistryRefresh <
        MASTER_REGISTRY_REFRESH_INTERVAL) {
        return;
    }
    if (millis() - lastMasterDiscoveryAttempt <
        MASTER_DISCOVERY_RETRY_INTERVAL) {
        return;
    }
    lastMasterDiscoveryAttempt = millis();
    Serial.println();
    Serial.println("[DISCOVERY] Refresh registry Master...");
    if (!discoverMasterFromFirebase()) {
        Serial.println("[DISCOVERY] Refresh gagal - IP Master cache tetap dipertahankan");
    }
}
void tcaSelect(uint8_t channel) {
    if (channel > 7) {
        return;
    }
    Wire.beginTransmission(0x70);
    Wire.write(1 << channel);
    Wire.endTransmission();
}
//  INISIALISASI BH1750
void initBH1750() {
    for (int i = 0; i < NUM_SENSOR; i++) {
        tcaSelect(i);
        lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
        delay(180);
    }
    Serial.println("BH1750 Ready");
}
//  INISIALISASI ADS1115
void initADS1115() {
    if (!ads1.begin(0x49)) {
        Serial.println("ADS1115 #1 (0x49) Tidak Ditemukan");
        Serial.println("[RECOVERY] ADS1115 error - menunggu reset WDT");
        while (true) {
            delay(1000);
        }
    }
    if (!ads2.begin(0x48)) {
        Serial.println("ADS1115 #2 (0x48) Tidak Ditemukan");
        Serial.println("[RECOVERY] ADS1115 error - menunggu reset WDT");
        while (true) {
            delay(1000);
        }
    }
    ads1.setGain(GAIN_TWOTHIRDS);
    ads2.setGain(GAIN_TWOTHIRDS);
    Serial.println("ADS1115 Ready");
}
//  INISIALISASI GP2Y
void initDustSensor() {
    for (int i = 0; i < NUM_SENSOR; i++) {
        pinMode(LED_PIN[i], OUTPUT);
        digitalWrite(LED_PIN[i], HIGH);
    }
    Serial.println("Dust Sensor Ready");
}
//  MEMBACA ADC
int16_t readADC(uint8_t sensor) {
    if (sensor < 3) {
        return ads1.readADC_SingleEnded(sensor);
    }
    return ads2.readADC_SingleEnded(sensor - 3);
}
//  MEMBACA ADC GP2Y: AVERAGE 20 SAMPLE
float readDustVoltage(uint8_t channel) {
    long adcSum = 0;
    for (int i = 0; i < NUM_ADC_SAMPLE; i++) {
        digitalWrite(LED_PIN[channel], LOW);
        delayMicroseconds(280);
        int16_t adc = readADC(channel);
        delayMicroseconds(40);
        digitalWrite(LED_PIN[channel], HIGH);
        delayMicroseconds(9680);
        adcSum += adc;
    }
    float adcAverage = (float)adcSum / NUM_ADC_SAMPLE;
    return adcAverage * ADC_LSB;
}
//  MEMBACA SENSOR BH1750
float readLight(uint8_t channel) {
    tcaSelect(channel);
    delay(5);
    float lux = lightMeter.readLightLevel();
    //  Jika gagal membaca, gunakan data valid terakhir.
    if (lux < 0) {
        return lastLux[channel];
    }
    //  Jika tiba-tiba membaca 0 lux, sedangkan sebelumnya bukan 0, kemungkinan pembacaan gagal.
    if ((lux == 0) && (lastLux[channel] > 1)) {
        return lastLux[channel];
    }
    lux *= LIGHT_MULTIPLIER[channel];
    lastLux[channel] = lux;
    return lux;
}
/*  KONVERSI TEGANGAN MENJADI PM2.5
Model kalibrasi: PM_RAW = V x K
PM_CAL = PM_RAW x CF[channel]
CF bersifat individual untuk setiap sensor. */
float calculateDust(uint8_t channel, float voltage) {
    float pmRaw = voltage * K;
    float pmCalibrated = pmRaw * CF[channel];
    return pmCalibrated;
}
//  MEMBACA SATU SENSOR
void readSensor(uint8_t channel) {
    //  Cahaya
    lightLux[channel] = readLight(channel);
    //  Debu
    dustVoltage[channel] = readDustVoltage(channel);
    dustPM[channel] = calculateDust(channel, dustVoltage[channel]);
    //  Simpan ke packet
    packet.debu[channel] = dustPM[channel];
    packet.cahaya[channel] = lightLux[channel];
}
//  MEMBACA SEMUA SENSOR
void readAllSensor() {
    for (
        uint8_t i = 0;
        i < NUM_SENSOR;
        i++
    ) {
        readSensor(i);
        esp_task_wdt_reset();
    }
}
//  TAMPILKAN DATA SERIAL MONITOR
void printData() {
    float totalDust = 0.0;
    float totalLight = 0.0;
    for (
        int i = 0;
        i < NUM_SENSOR;
        i++
    ) {
        totalDust += dustPM[i];
        totalLight += lightLux[i];
    }
    Serial.println();
    Serial.println("==============================================================");
    Serial.println("                      NODE A");
    Serial.println("==============================================================");
    Serial.printf("%-6s %-8s %-10s %-12s %-10s\n",
        "S", "ADC(V)", "Voltage", "PM2.5", "Lux");
    Serial.println("--------------------------------------------------------------");
    for (
        int i = 0;
        i < NUM_SENSOR;
        i++
    ) {
        float adc = dustVoltage[i] / ADC_LSB;
        Serial.printf("S%-5d %-8.1f %-10.4f %-12.2f %-10.2f\n",
            i, adc, dustVoltage[i], dustPM[i], lightLux[i]);
    }
    Serial.println("--------------------------------------------------------------");
    Serial.printf("Average PM2.5 : %.2f ug/m3\n", totalDust / NUM_SENSOR);
    Serial.printf("Average Lux   : %.2f lux\n", totalLight / NUM_SENSOR);
    Serial.println("==============================================================");
}
//  NETWORK DIAGNOSTIC - NODE A
void printNetworkInfo() {
    Serial.println();
    Serial.println("==================================================");
    Serial.println("              NODE A NETWORK DIAGNOSTIC");
    Serial.println("==================================================");
    Serial.print("[NETWORK] Status       : ");
    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("CONNECTED");
    } else {
        Serial.println("DISCONNECTED");
    }
    Serial.print("[NETWORK] SSID         : ");
    Serial.println(WiFi.SSID());
    Serial.print("[NETWORK] BSSID        : ");
    Serial.println(WiFi.BSSIDstr());
    Serial.print("[NETWORK] IP Address   : ");
    Serial.println(WiFi.localIP());
    Serial.print("[NETWORK] Subnet Mask  : ");
    Serial.println(WiFi.subnetMask());
    Serial.print("[NETWORK] Gateway      : ");
    Serial.println(WiFi.gatewayIP());
    Serial.print("[NETWORK] DNS          : ");
    Serial.println(WiFi.dnsIP());
    Serial.print("[NETWORK] Channel      : ");
    Serial.println(WiFi.channel());
    Serial.print("[NETWORK] RSSI         : ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm");
    Serial.print("[NETWORK] MAC Address  : ");
    Serial.println(WiFi.macAddress());
    Serial.println("--------------------------------------------------");
    Serial.println("[DISCOVERY] Master IP : Firebase /Network/Master/ip");
    Serial.print("[MASTER] Cached IP    : ");
    if (masterFound) {
        Serial.println(masterIP);
    } else {
        Serial.println("UNKNOWN");
    }
    Serial.print("[MASTER] Cached Port  : ");
    Serial.println(masterPort);
}
//  CARI MASTER MELALUI FIREBASE REGISTRY: KIRIM DATA KE MASTER VIA HTTP
void sendData() {
    //  1. CEK WI-FI
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println();
        Serial.println("[WI-FI] Koneksi terputus");
        startWiFiRecovery();
        return;
    }
    //  2. DISCOVERY JIKA BELUM ADA IP MASTER
    if (!masterFound) {
        if (!recoverMasterDiscovery()) {
            Serial.println(
                "[HTTP] Pengiriman dibatalkan - IP Master belum tersedia"
            );
            return;
        }
    }
    //  3. BENTUK URL DINAMIS
    String masterURL =
        "http://" +
        masterIP.toString() +
        ":" +
        String(masterPort) +
        "/api/nodeA";
    //  4. BENTUK JSON
    String json = "{";
    json += "\"nodeId\":";
    json += String(NODE_ID);
    json += ",";
    json += "\"debu\":[";
    for (int i = 0; i < NUM_SENSOR; i++) {
        json += String(dustPM[i], 2);
        if (i < NUM_SENSOR - 1) {
            json += ",";
        }
    }
    json += "],";
    json += "\"cahaya\":[";
    for (int i = 0; i < NUM_SENSOR; i++) {
        json += String(lightLux[i], 2);
        if (i < NUM_SENSOR - 1) {
            json += ",";
        }
    }
    json += "]";
    json += "}";
    Serial.println();
    Serial.println(
        "=============================================================="
    );
    Serial.println("[HTTP] Mengirim data Node A ke Master");
    Serial.print("[HTTP] Master IP : ");
    Serial.println(masterIP);
    Serial.print("[HTTP] Port      : ");
    Serial.println(masterPort);
    Serial.print("[HTTP] URL       : ");
    Serial.println(masterURL);
    Serial.print("[HTTP] Payload   : ");
    Serial.println(json);
    //  5. HTTP POST DENGAN TIMEOUT TERBATAS
    HTTPClient http;
    http.setConnectTimeout(HTTP_CONNECT_TIMEOUT);
    http.setTimeout(HTTP_REQUEST_TIMEOUT);
    if (!http.begin(masterURL)) {
        Serial.println("[HTTP] begin() gagal");
        consecutiveHttpFailures++;
        //  Paksa refresh registry pada kegagalan koneksi.
        lastMasterDiscoveryAttempt = 0;
        if (!discoverMasterFromFirebase()) {
            Serial.println("[DISCOVERY] Firebase gagal - cache IP Master tetap digunakan");
        }
        if (consecutiveHttpFailures >= MAX_CONSECUTIVE_HTTP_FAILURES) {
            Serial.println("[RECOVERY] HTTP connection gagal berulang - memulai Wi-Fi recovery");
            startWiFiRecovery();
        }
        Serial.println("==============================================================");
        return;
    }
    http.addHeader("Content-Type", "application/json");
    int httpResponseCode = http.POST(json);
    if (httpResponseCode > 0) {
        Serial.print("[HTTP] Response Code : ");
        Serial.println(httpResponseCode);
        String response = http.getString();
        Serial.print("[HTTP] Response      : ");
        Serial.println(response);
        //  HTTP 2xx = Node A benar-benar berhasil mencapai Master.
        if (httpResponseCode >= 200 &&
            httpResponseCode < 300) {
            consecutiveHttpFailures = 0;
            masterFound = true;
        } else {
            /*  Master reachable, tetapi menolak/menangani request sebagai
            non-2xx. Ini bukan bukti Wi-Fi stack rusak. */
            consecutiveHttpFailures = 0;
            Serial.println("[HTTP] Master terjangkau, tetapi response bukan 2xx");
        }
    } else {
        Serial.print("[HTTP] Gagal : ");
        Serial.println(http.errorToString(httpResponseCode));
        consecutiveHttpFailures++;
        /*  Jangan langsung menghapus IP Master. IP tersebut tetap valid sebagai
        cache RAM dan boleh digunakan ulang jika Firebase sedang tidak tersedia. */
        Serial.println("[DISCOVERY] Mencoba refresh IP Master melalui Firebase...");
        lastMasterDiscoveryAttempt = 0;
        if (!discoverMasterFromFirebase()) {
            Serial.println("[DISCOVERY] Refresh Firebase gagal - gunakan cache IP Master");
        }
        if (consecutiveHttpFailures >= MAX_CONSECUTIVE_HTTP_FAILURES) {
            Serial.println("[RECOVERY] HTTP connection gagal berulang - memulai Wi-Fi recovery");
            consecutiveHttpFailures = 0;
            startWiFiRecovery();
        }
    }
    http.end();
    Serial.println("==============================================================");
}
void setup() {
    Serial.begin(115200);
    delay(1000);
    initializeWatchdog();
    Wire.begin();
    packet.nodeId = NODE_ID;
    Serial.println();
    Serial.println("==========================================");
    Serial.println("NODE A - WiFi HTTP");
    Serial.println("Wireless Sensor Network");
    Serial.println("==========================================");
    //  1. Wi-Fi
    initWiFi();
    //  2. Firebase hanya untuk discovery IP Master, Tidak digunakan sebagai jalur pengiriman data sensor.
    initFirebaseDiscovery();
    //  3. Coba discovery awal, tetapi jangan membuat startup hang jika Firebase sedang tidak tersedia.
    if (!discoverMasterFromFirebase()) {
        Serial.println("[DISCOVERY] Startup discovery gagal - akan dicoba kembali dari loop");
    }
    printNetworkInfo();
    //  4. Sensor
    initADS1115();
    initDustSensor();
    initBH1750();
    Serial.println();
    Serial.println("Initialization Complete");
    Serial.println("==========================================");
}
//  LOOP UTAMA
void loop() {
    esp_task_wdt_reset();
    //  CONNECTION RECOVERY
    handleWiFiRecovery();
    handleFirebaseRecovery();
    esp_task_wdt_reset();
    //  Refresh IP Master secara periodik tanpa mengganggu cache IP jika Firebase sedang offline.
    refreshMasterRegistryIfDue();
    esp_task_wdt_reset();
    unsigned long currentMillis = millis();
    if (currentMillis - previousMillis >= SEND_INTERVAL) {
        previousMillis = currentMillis;
        //  BACA SELURUH SENSOR
        readAllSensor();
        esp_task_wdt_reset();
        //  TAMPILKAN SERIAL
        printData();
        esp_task_wdt_reset();
        //  KIRIM HTTP KE MASTER
        sendData();
    }
    esp_task_wdt_reset();
}