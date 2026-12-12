//  NODE B FIRMWARE: ESP-NOW + AUTO CHANNEL DISCOVERY
//  LIBRARY
#include <Wire.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Adafruit_ADS1X15.h>
#include <BH1750.h>
#include <esp_task_wdt.h>
#include <esp_mac.h>
using namespace std;
//  KONSTANTA SISTEM
#define NODE_ID                 2
#define NUM_SENSOR              4
#define NUM_ADC_SAMPLE          20
#define SEND_INTERVAL           10000
#define ADC_LSB                 0.0001875f
//  RECOVERY / WATCHDOG
const unsigned long ESPNOW_RECOVERY_RETRY_INTERVAL = 5000;
const unsigned long TASK_WDT_TIMEOUT_MS = 15000;
const uint8_t MAX_FAILED_SENDS_BEFORE_RECOVERY = 3;
bool espNowReady = false;
bool espNowRecoveryActive = false;
unsigned long lastEspNowRecoveryAttempt = 0;
unsigned long espNowFailureStartedAt = 0;
const char* TARGET_SSID = "UNTIRTA";
const float K = 200.0f;
const float CORRECTION_FACTOR[NUM_SENSOR] = {0.0980f, 2.5617f, 1.4121f, 1.4410f};
//  KALIBRASI SENSOR CAHAYA
const float LIGHT_MULTIPLIER[NUM_SENSOR] = {1.49, 1.24, 1.19, 1.33};
//  PIN LED GP2Y
const uint8_t LED_PIN[NUM_SENSOR] = {13, 14, 27, 26};
//  MAC ADDRESS MASTER
uint8_t masterAddress[] = {0x3c, 0x8a, 0x1f, 0x08, 0x47, 0x84};
// STRUKTUR DATA
typedef struct {
    uint8_t nodeId;
    float debu[NUM_SENSOR];
    float cahaya[NUM_SENSOR];
} SensorPacket;
SensorPacket packet;
//  OBJECT SENSOR
Adafruit_ADS1115 ads;
BH1750 lightMeter;
//  OBJECT ESP-NOW
esp_now_peer_info_t peerInfo;
//  VARIABEL PEMBACAAN SENSOR
float dustVoltage[NUM_SENSOR];
float dustPM[NUM_SENSOR];
float lightLux[NUM_SENSOR];
float lastLux[NUM_SENSOR] = {0};
//  STATUS ESP-NOW
uint8_t espNowChannel = 0;
volatile bool lastSendSuccess = false;
volatile bool sendCallbackReceived = false;
uint8_t failedSendCount = 0;
//  TIMER SISTEM
unsigned long previousMillis = 0;
//  CALLBACK ESP-NOW
void onDataSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {
    sendCallbackReceived = true;
    if (status == ESP_NOW_SEND_SUCCESS) {
        lastSendSuccess = true;
        failedSendCount = 0;
        Serial.println("[ESP-NOW] Status : SUCCESS");
    } else {
        lastSendSuccess = false;
        failedSendCount++;
        if (failedSendCount >= MAX_FAILED_SENDS_BEFORE_RECOVERY) {
            espNowRecoveryActive = true;
            if (espNowFailureStartedAt == 0) {
                espNowFailureStartedAt = millis();
            }
        }
        Serial.println("[ESP-NOW] Status : FAILED");
        Serial.print("[ESP-NOW] Failed Count : ");
        Serial.println(failedSendCount);
    }
}
//  Forward declaration
bool initEspNow();
//  CONNECTION RECOVERY / WATCHDOG
void initializeWatchdog() {
    esp_task_wdt_config_t wdtConfig = {
        .timeout_ms = TASK_WDT_TIMEOUT_MS,
        .idle_core_mask = (1 << portNUM_PROCESSORS) - 1,
        .trigger_panic = true
    };
    //  ESP32 Arduino core dapat sudah menginisialisasi TWDT.
    //  Cek status dahulu agar tidak memunculkan: "TWDT already initialized".
    esp_err_t result = esp_task_wdt_reconfigure(&wdtConfig);
    if (result == ESP_ERR_INVALID_STATE) {
        //  TWDT belum aktif, sehingga baru dilakukan initialization.
        result = esp_task_wdt_init(&wdtConfig);
    }
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
        Serial.print("[WDT] Init/Reconfigure gagal : ");
        Serial.println(result);
    }
    result = esp_task_wdt_add(NULL);
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
        Serial.print("[WDT] Add task gagal : ");
        Serial.println(result);
    }
    esp_task_wdt_reset();
    Serial.println("[WDT] Task Watchdog aktif");
}
void handleEspNowRecovery() {
    esp_task_wdt_reset();
    if (espNowReady && !espNowRecoveryActive) {
        return;
    }
    if (millis() - lastEspNowRecoveryAttempt < ESPNOW_RECOVERY_RETRY_INTERVAL) {
        return;
    }
    lastEspNowRecoveryAttempt = millis();
    unsigned long recoveryDuration = 0;
    if (espNowFailureStartedAt != 0) {
        recoveryDuration = millis() - espNowFailureStartedAt;
    }
    Serial.println();
    Serial.println("[RECOVERY] ESP-NOW recovery dimulai");
    if (recoveryDuration > 0) {
        Serial.print("[RECOVERY] Failure duration : ");
        Serial.print(recoveryDuration);
        Serial.println(" ms");
    }
    espNowReady = false;
    esp_now_deinit();
    esp_task_wdt_reset();
    bool recovered = initEspNow();
    if (recovered) {
        Serial.println("[RECOVERY] ESP-NOW recovery berhasil");
        espNowRecoveryActive = false;
        espNowFailureStartedAt = 0;
        failedSendCount = 0;
    } else {
        Serial.println("[RECOVERY] ESP-NOW recovery belum berhasil");
        espNowRecoveryActive = true;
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
    for (
        int i = 0;
        i < NUM_SENSOR;
        i++
    ) {
        tcaSelect(i);
        lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
        delay(180);
    }
    Serial.println("BH1750 Ready");
}
//  CARI CHANNEL ROUTER
int findRouterChannel() {
    Serial.println();
    Serial.println("==========================================");
    Serial.println("[CHANNEL] Mencari Wi-Fi...");
    Serial.print("[CHANNEL] Target SSID : ");
    Serial.println(TARGET_SSID);
    //  Scan jaringan Wi-Fi
    esp_task_wdt_reset();
    int networkCount = WiFi.scanNetworks();
    esp_task_wdt_reset();
    if (networkCount <= 0) {
        Serial.println("[CHANNEL] Tidak ada jaringan ditemukan");
        WiFi.scanDelete();
        return 0;
    }
    Serial.print("[CHANNEL] Jumlah jaringan ditemukan : ");
    Serial.println(networkCount);
    //  Cari SSID target
    for (
        int i = 0;
        i < networkCount;
        i++
    ) {
        String foundSSID = WiFi.SSID(i);
        if (foundSSID == TARGET_SSID) {
            int channel = WiFi.channel(i);
            Serial.println("[CHANNEL] Target ditemukan!");
            Serial.print("[CHANNEL] SSID    : ");
            Serial.println(foundSSID);
            Serial.print("[CHANNEL] Channel : ");
            Serial.println(channel);
            Serial.print("[CHANNEL] RSSI    : ");
            Serial.print(WiFi.RSSI(i));
            Serial.println(" dBm");
            WiFi.scanDelete();
            return channel;
        }
    }
    WiFi.scanDelete();
    Serial.println("[CHANNEL] Target SSID tidak ditemukan");
    return 0;
}
//  SET RADIO CHANNEL
bool setRadioChannel(uint8_t channel) {
    esp_err_t result = esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    if (result != ESP_OK) {
        Serial.print("[CHANNEL] Gagal set channel. Error : ");
        Serial.println(result);
        return false;
    }
    //  VERIFIKASI CHANNEL
    uint8_t primary;
    wifi_second_chan_t second;
    esp_wifi_get_channel(&primary, &second);
    Serial.print("[CHANNEL] Radio ESP32 sekarang : ");
    Serial.println(primary);
    espNowChannel = primary;
    return (primary == channel);
}
/*  MAC ADDRESS HARDWARE YANG STABIL: Mengambil MAC factory interface Wi-Fi STA secara langsung agar
diagnostic tetap benar walaupun interface sedang di-reset saat recovery. */
String getNodeMacAddress() {
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char macString[18];
    snprintf(macString, sizeof(macString), "%02X:%02X:%02X:%02X:%02X:%02X",
    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return String(macString);
}
//  INISIALISASI ESP-NOW
bool initEspNow() {
    Serial.println();
    Serial.println("==========================================");
    Serial.println("[ESP-NOW] Initialization");
    esp_task_wdt_reset();
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(true, true);
    delay(300);
    esp_task_wdt_reset();
    Serial.print("[ESP-NOW] Node B MAC : ");
    Serial.println(getNodeMacAddress());
    int detectedChannel = findRouterChannel();
    if (detectedChannel == 0) {
        Serial.println("[ESP-NOW] ERROR: Channel router tidak ditemukan");
        Serial.println("[RECOVERY] ESP-NOW akan dicoba kembali dari loop");
        espNowReady = false;
        return false;
    }
    if (!setRadioChannel(detectedChannel)) {
        Serial.println("[ESP-NOW] ERROR: Gagal mengatur channel");
        Serial.println("[RECOVERY] ESP-NOW akan dicoba kembali dari loop");
        espNowReady = false;
        return false;
    }
    esp_task_wdt_reset();
    esp_now_deinit();
    if (esp_now_init() != ESP_OK) {
        Serial.println("[ESP-NOW] Initialization FAILED");
        espNowReady = false;
        return false;
    }
    Serial.println("[ESP-NOW] Initialization OK");
    esp_now_register_send_cb(onDataSent);
    memset(&peerInfo, 0, sizeof(peerInfo));
    memcpy(peerInfo.peer_addr, masterAddress, 6);
    peerInfo.channel = espNowChannel;
    peerInfo.encrypt = false;
    esp_err_t peerResult = esp_now_add_peer(&peerInfo);
    if (peerResult != ESP_OK) {
        Serial.print("[ESP-NOW] Add Peer FAILED : ");
        Serial.println(peerResult);
        esp_now_deinit();
        espNowReady = false;
        return false;
    }
    failedSendCount = 0;
    sendCallbackReceived = false;
    lastSendSuccess = false;
    espNowRecoveryActive = false;
    espNowFailureStartedAt = 0;
    espNowReady = true;
    Serial.println("[ESP-NOW] Master Peer Added");
    Serial.print("[ESP-NOW] Master Channel : ");
    Serial.println(espNowChannel);
    Serial.println("[ESP-NOW] READY");
    Serial.println("==========================================");
    return true;
}
//  INISIALISASI ADS1115
void initADS1115() {
    if (!ads.begin(0x48)) {
        Serial.println("ADS1115 Not Detected");
        Serial.println("[RECOVERY] ADS1115 error - menunggu reset WDT");
        while (true) {
            delay(1000);
        }
    }
    ads.setGain(GAIN_TWOTHIRDS);
    Serial.println("ADS1115 Ready");
}
//  INISIALISASI GP2Y
void initDustSensor() {
    for (
        int i = 0;
        i < NUM_SENSOR;
        i++
    ) {
        pinMode(LED_PIN[i], OUTPUT);
        digitalWrite(LED_PIN[i], HIGH);
    }
    Serial.println("Dust Sensor Ready");
}
//  MEMBACA ADC GP2Y, AVERAGE 20 SAMPLE
float readDustVoltage(uint8_t channel) {
    long adcSum = 0;
    for (
        int i = 0;
        i < NUM_ADC_SAMPLE;
        i++
    ) {
        digitalWrite(LED_PIN[channel], LOW);
        delayMicroseconds(280);
        int16_t adc = ads.readADC_SingleEnded(channel);
        delayMicroseconds(40);
        digitalWrite(LED_PIN[channel], HIGH);
        delayMicroseconds(9680);
        adcSum += adc;
    }
    float adcAverage = (float)adcSum / NUM_ADC_SAMPLE;
    return (adcAverage * ADC_LSB);
}
//  MEMBACA SENSOR BH1750
float readLight(uint8_t channel) {
    tcaSelect(channel);
    delay(5);
    float lux = lightMeter.readLightLevel();
    //  Jika gagal membaca, gunakan data valid terakhir
    if (lux < 0) {
        return lastLux[channel];
    }
    //  Jika tiba-tiba 0, gunakan nilai terakhir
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
    float pmCalibrated = pmRaw * CORRECTION_FACTOR[channel];
    return pmCalibrated;
}
//  MEMBACA SATU SENSOR
void readSensor(uint8_t channel) {
    //  CAHAYA
    lightLux[channel] = readLight(channel);
    //  DEBU
    dustVoltage[channel] = readDustVoltage(channel);
    dustPM[channel] = calculateDust(channel, dustVoltage[channel]);
    //  SIMPAN KE PACKET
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
//  KIRIM DATA KE MASTER
void sendData() {
    esp_task_wdt_reset();
    if (!espNowReady) {
        Serial.println("[ESP-NOW] Belum READY - paket tidak dikirim");
        espNowRecoveryActive = true;
        return;
    }
    if (espNowRecoveryActive) {
        Serial.println("[ESP-NOW] Recovery sedang diperlukan - paket tidak dikirim");
        return;
    }
    Serial.println();
    Serial.println("--------------------------------------------------------------");
    Serial.print("[ESP-NOW] Packet Size : ");
    Serial.println(sizeof(packet));
    Serial.print("[ESP-NOW] Channel     : ");
    Serial.println(espNowChannel);
    sendCallbackReceived = false;
    esp_err_t result = esp_now_send(masterAddress, (uint8_t *)&packet, sizeof(packet));
    esp_task_wdt_reset();
    if (result == ESP_OK) {
        Serial.println("[ESP-NOW] Send Request : OK");
    } else {
        Serial.print("[ESP-NOW] Send Request Error : ");
        Serial.println(result);
        failedSendCount++;
        if (failedSendCount >= MAX_FAILED_SENDS_BEFORE_RECOVERY) {
            Serial.println("[RECOVERY] Send request gagal berulang - ESP-NOW recovery");
            espNowRecoveryActive = true;
            if (espNowFailureStartedAt == 0) {
                espNowFailureStartedAt = millis();
            }
        }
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
    Serial.println("                      NODE B");
    Serial.println("==============================================================");
    Serial.printf("%-6s %-8s %-10s %-12s %-10s\n", "S", "ADC(V)", "Voltage", "PM2.5", "Lux");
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
//  SETUP
void setup() {
    Serial.begin(115200);
    delay(1000);
    initializeWatchdog();
    Wire.begin();
    packet.nodeId = NODE_ID;
    Serial.println();
    Serial.println("==========================================");
    Serial.println("NODE B - ESP-NOW AUTO CHANNEL");
    Serial.println("Wireless Sensor Network");
    Serial.println("==========================================");
    //  ESP-NOW
    if (!initEspNow()) {
        Serial.println("[RECOVERY] ESP-NOW belum READY saat startup");
    }
    //  SENSOR
    initADS1115();
    initDustSensor();
    initBH1750();
    Serial.println();
    Serial.println("Initialization Complete");
}
//  LOOP UTAMA
void loop() {
    esp_task_wdt_reset();
    //  CONNECTION / ESP-NOW RECOVERY
    handleEspNowRecovery();
    esp_task_wdt_reset();
    if (!espNowReady) {
        delay(10);
        esp_task_wdt_reset();
        return;
    }
    unsigned long currentMillis = millis();
    if (currentMillis - previousMillis >= SEND_INTERVAL) {
        previousMillis = currentMillis;
        readAllSensor();
        esp_task_wdt_reset();
        printData();
        esp_task_wdt_reset();
        sendData();
    }
    esp_task_wdt_reset();
}
