//  MASTER GATEWAY FIRMWARE
//  LIBRARY
#include <WiFi.h>
#include <WebServer.h>
#include <esp_now.h>
#include <FirebaseESP32.h>
#include <addons/TokenHelper.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <time.h>
#include <esp_task_wdt.h>
//  FORWARD DECLARATION UNTUK ARDUINO AUTO-PROTOTYPE
//  Arduino IDE dapat membuat prototype fungsi sebelum struct didefinisikan.
//  Forward declaration ini memastikan tipe dikenal sejak tahap tersebut.
struct SensorIngressEvent;
//  KREDENSIAL WI-FI
const char *ssid = "UNTIRTA";
const char *password = "untirtajawara";
const char *MASTER_HOSTNAME = "wsn-master";
//  KONFIGURASI FIREBASE
#define FIREBASE_HOST \
    "jte-iot-monitoring-default-rtdb.asia-southeast1.firebasedatabase.app"
//  Web API Key project Firebase.
#define FIREBASE_API_KEY \
    "AIzaSyDjlduyA6bumAHVw-QZyzfnqWQPuJlWpSc"
//  Akun Firebase Authentication khusus Master Gateway.
#define FIREBASE_MASTER_EMAIL \
    "master.gateway@jte-wsn-monitoring.local"
#define FIREBASE_MASTER_PASSWORD \
    "rifatpengenlulus"
//  OBJECT FIREBASE
FirebaseData fbdo;
FirebaseConfig config;
FirebaseAuth auth;
//  FIREBASE TIMEOUT POLICY
//  Sensor publish memakai timeout normal. Maintenance memakai timeout lebih pendek
//  karena kegagalannya aman untuk dijadwalkan ulang dan tidak boleh memblokir loop lama.
const unsigned long FIREBASE_SENSOR_NETWORK_RECONNECT_TIMEOUT = 10000;
const unsigned long FIREBASE_SENSOR_SOCKET_CONNECTION_TIMEOUT = 10000;
const unsigned long FIREBASE_SENSOR_SERVER_RESPONSE_TIMEOUT = 10000;
const unsigned long FIREBASE_SENSOR_SSL_HANDSHAKE_TIMEOUT = 120000;
const unsigned long FIREBASE_MAINTENANCE_NETWORK_RECONNECT_TIMEOUT = 2000;
const unsigned long FIREBASE_MAINTENANCE_SOCKET_CONNECTION_TIMEOUT = 2000;
const unsigned long FIREBASE_MAINTENANCE_SERVER_RESPONSE_TIMEOUT = 2000;
const unsigned long FIREBASE_MAINTENANCE_SSL_HANDSHAKE_TIMEOUT = 3000;
const unsigned long FIREBASE_STARTUP_NETWORK_RECONNECT_TIMEOUT = 5000;
const unsigned long FIREBASE_STARTUP_SOCKET_CONNECTION_TIMEOUT = 5000;
const unsigned long FIREBASE_STARTUP_SERVER_RESPONSE_TIMEOUT = 5000;
const unsigned long FIREBASE_STARTUP_SSL_HANDSHAKE_TIMEOUT = 5000;
//  WATCHDOG
//  Timeout Master dibuat lebih panjang dari timeout maksimum Firebase sensor.
//  WDT hanya di-feed setelah pekerjaan blocking yang dibatasi timeout selesai.
const unsigned long TASK_WDT_TIMEOUT_MS = 180000;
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
void beginFirebaseStartupTimeout() {
    config.timeout.networkReconnect = FIREBASE_STARTUP_NETWORK_RECONNECT_TIMEOUT;
    config.timeout.socketConnection = FIREBASE_STARTUP_SOCKET_CONNECTION_TIMEOUT;
    config.timeout.serverResponse = FIREBASE_STARTUP_SERVER_RESPONSE_TIMEOUT;
    config.timeout.sslHandshake = FIREBASE_STARTUP_SSL_HANDSHAKE_TIMEOUT;
}
void beginFirebaseMaintenanceTimeout() {
    config.timeout.networkReconnect = FIREBASE_MAINTENANCE_NETWORK_RECONNECT_TIMEOUT;
    config.timeout.socketConnection = FIREBASE_MAINTENANCE_SOCKET_CONNECTION_TIMEOUT;
    config.timeout.serverResponse = FIREBASE_MAINTENANCE_SERVER_RESPONSE_TIMEOUT;
    config.timeout.sslHandshake = FIREBASE_MAINTENANCE_SSL_HANDSHAKE_TIMEOUT;
}
void endFirebaseMaintenanceTimeout() {
    config.timeout.networkReconnect = FIREBASE_SENSOR_NETWORK_RECONNECT_TIMEOUT;
    config.timeout.socketConnection = FIREBASE_SENSOR_SOCKET_CONNECTION_TIMEOUT;
    config.timeout.serverResponse = FIREBASE_SENSOR_SERVER_RESPONSE_TIMEOUT;
    config.timeout.sslHandshake = FIREBASE_SENSOR_SSL_HANDSHAKE_TIMEOUT;
}
//  CONNECTION RECOVERY
const unsigned long WIFI_RECONNECT_INTERVAL = 5000;
const unsigned long WIFI_CONNECT_TIMEOUT = 15000;
//  SENSOR PRIORITY
//  Setelah event sensor selesai diproses, beri jalur sensor waktu tenang
//  sebelum maintenance Firebase boleh dijalankan kembali.
const unsigned long SENSOR_PRIORITY_GUARD_MS = 1500;
//  Pending Queue hanya dijalankan setelah jalur sensor cukup lama idle.
const unsigned long PENDING_QUEUE_PRIORITY_GUARD_MS = 3000;
unsigned long lastSensorProcessAt = 0;
//  MASTER DIAGNOSTIC STATE
uint32_t diagnosticFirebaseSuccess = 0;
uint32_t diagnosticFirebaseFailure = 0;
uint32_t diagnosticHistorySuccess = 0;
uint32_t diagnosticHistoryFailure = 0;
uint32_t diagnosticRealtimeSuccess = 0;
uint32_t diagnosticRealtimeFailure = 0;
uint32_t diagnosticRetrySuccess = 0;
uint32_t diagnosticRetryFailure = 0;
uint32_t diagnosticWiFiRecoveryCount = 0;
uint32_t diagnosticNtpRecoveryCount = 0;
uint32_t diagnosticLastEventCounter = 0;
String diagnosticLastEventId = "";
String diagnosticLastFailureReason = "";
uint64_t diagnosticLastFirebasePublishTimestamp = 0;
unsigned long diagnosticLastFirebaseSuccessAt = 0;
unsigned long diagnosticLastFirebaseFailureAt = 0;
unsigned long diagnosticLastWiFiRecoveryAt = 0;
unsigned long diagnosticLastNtpRecoveryAt = 0;
//  EVENT TIME / NTP
const char *NTP_SERVER_1 = "pool.ntp.org";
const char *NTP_SERVER_2 = "time.nist.gov";
const unsigned long NTP_SYNC_TIMEOUT = 10000;
bool timeSynchronized = false;
unsigned long lastNtpSyncAttempt = 0;
const unsigned long NTP_RETRY_INTERVAL = 30000;
void initializeEventTime() {
    lastNtpSyncAttempt = millis();
    Serial.println();
    Serial.println("[TIME] Sinkronisasi waktu NTP...");
    configTime(0, 0, NTP_SERVER_1, NTP_SERVER_2);
    unsigned long startTime = millis();
    time_t now = time(nullptr);
    while (now < 1700000000 && millis() - startTime < NTP_SYNC_TIMEOUT) {
        esp_task_wdt_reset();
        delay(250);
        Serial.print(".");
        now = time(nullptr);
    }
    Serial.println();
    if (now >= 1700000000) {
        timeSynchronized = true;
        Serial.println("[TIME] NTP synchronized");
        Serial.print("[TIME] Unix timestamp : ");
        Serial.println((unsigned long)now);
    } else {
        timeSynchronized = false;
        Serial.println("[TIME] WARNING: NTP synchronization failed");
    }
}
uint64_t getEventTimestamp() {
    time_t now = time(nullptr);
    if (now < 1700000000) {
        timeSynchronized = false;
        Serial.println("[TIME] WARNING: Event timestamp belum valid");
        return 0;
    }
    timeSynchronized = true;
    return ((uint64_t)now * 1000ULL);
}
void handleNtpRecovery() {
    //  Jika waktu sudah valid, tidak perlu recovery.
    if (timeSynchronized) {
        return;
    }
    //  Jangan mencoba terlalu sering.
    if (millis() - lastNtpSyncAttempt < NTP_RETRY_INTERVAL) {
        return;
    }
    //  NTP hanya bisa dicoba jika Wi-Fi tersedia.
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    lastNtpSyncAttempt = millis();
    Serial.println();
    Serial.println("[TIME] NTP belum valid");
    Serial.println("[TIME] Mencoba sinkronisasi ulang...");
    initializeEventTime();
    if (timeSynchronized) {
        Serial.println("[TIME] NTP recovery berhasil");
        diagnosticNtpRecoveryCount++;
        diagnosticLastNtpRecoveryAt = millis();
    }
    else {
        Serial.println("[TIME] NTP recovery gagal");
    }
}
//  EVENT TIME / NTP
unsigned long lastWiFiReconnectAttempt = 0;
unsigned long wifiDisconnectStartedAt = 0;
bool wifiRecoveryActive = false;
bool firebaseRecoveryActive = false;
unsigned long firebaseRecoveryStartedAt = 0;
unsigned long lastFirebaseRecoveryAttempt = 0;
uint32_t firebaseRecoveryAttemptCount = 0;
const unsigned long FIREBASE_RECOVERY_RETRY_INTERVAL = 15000;
const unsigned long FIREBASE_HARD_RECOVERY_TIMEOUT = 300000;
const unsigned long FIREBASE_HARD_RECOVERY_MIN_ATTEMPTS = 3;
void startWiFiRecovery() {
    if (wifiRecoveryActive) {
        return;
    }
    wifiRecoveryActive = true;
    wifiDisconnectStartedAt = millis();
    Serial.println();
    Serial.println("[RECOVERY] Wi-Fi connection lost");
    Serial.println("[RECOVERY] Memulai Wi-Fi recovery...");
    WiFi.disconnect(false);
    delay(100);
    WiFi.begin(ssid, password);
    lastWiFiReconnectAttempt = millis();
    Serial.println("[RECOVERY] Wi-Fi connection attempt dimulai");
}
void handleWiFiRecovery() {
    //  1. WI-FI SUDAH TERHUBUNG
    if (WiFi.status() == WL_CONNECTED) {
        if (wifiRecoveryActive) {
            unsigned long recoveryDuration = millis() - wifiDisconnectStartedAt;
            Serial.println();
            Serial.println("[RECOVERY] Wi-Fi kembali terhubung");
            diagnosticWiFiRecoveryCount++;
            diagnosticLastWiFiRecoveryAt = millis();
            Serial.print("[RECOVERY] Recovery duration : ");
            Serial.print(recoveryDuration);
            Serial.println(" ms");
            Serial.print("[RECOVERY] IP Address : ");
            Serial.println(WiFi.localIP());
            Serial.println("[RECOVERY] Sinkronisasi waktu NTP diperlukan");
            initializeEventTime();
            wifiRecoveryActive = false;
            //  Wi-Fi sudah pulih, tetapi kesehatan Firebase harus diverifikasi ulang.
            //  Recovery timer di-reset agar durasi unhealthy Firebase dimulai dari
            //  koneksi Wi-Fi yang baru pulih, bukan dari kejadian sebelumnya.
            firebaseRecoveryActive = false;
            requestFirebaseRecovery("Wi-Fi kembali terhubung; verifikasi Firebase diperlukan");
        }
        return;
    }
    //  2. BELUM MASUK MODE RECOVERY
    if (!wifiRecoveryActive) {
        startWiFiRecovery();
        return;
    }
    //  3. CONNECTION ATTEMPT MASIH DIBERI WAKTU
    if (millis() - lastWiFiReconnectAttempt < WIFI_CONNECT_TIMEOUT) {
        return;
    }
    /*  4. CONNECTION ATTEMPT TIMEOUT: Hentikan attempt sebelumnya terlebih dahulu.
    Jangan langsung memanggil WiFi.begin() ketika stack Wi-Fi masih dianggap sedang connecting. */
    Serial.println();
    Serial.println("[RECOVERY] Wi-Fi connection attempt timeout");
    Serial.println("[RECOVERY] Menghentikan attempt sebelumnya...");
    WiFi.disconnect(false, false);
    delay(300);
    WiFi.mode(WIFI_STA);
    delay(100);
    Serial.println("[RECOVERY] Memulai Wi-Fi connection attempt baru...");
    WiFi.begin(ssid, password);
    lastWiFiReconnectAttempt = millis();
    Serial.println("[RECOVERY] Wi-Fi connection attempt dimulai ulang");
}
void requestFirebaseRecovery(const char *reason) {
    if (!firebaseRecoveryActive) {
        firebaseRecoveryActive = true;
        firebaseRecoveryStartedAt = millis();
        lastFirebaseRecoveryAttempt = 0;
        firebaseRecoveryAttemptCount = 0;
        Serial.print("[RECOVERY] Firebase recovery dimulai : ");
        Serial.println(reason);
    }
    else {
        Serial.print("[RECOVERY] Firebase masih unhealthy : ");
        Serial.println(reason);
    }
}
void markFirebaseHealthy(const char *source) {
    if (firebaseRecoveryActive) {
        unsigned long recoveryDuration = millis() - firebaseRecoveryStartedAt;
        Serial.println("[RECOVERY] Firebase kembali sehat");
        Serial.print("[RECOVERY] Recovery duration : ");
        Serial.print(recoveryDuration);
        Serial.println(" ms");
        Serial.print("[RECOVERY] Verified by      : ");
        Serial.println(source);
    }
    firebaseRecoveryActive = false;
    firebaseRecoveryStartedAt = 0;
    lastFirebaseRecoveryAttempt = 0;
    firebaseRecoveryAttemptCount = 0;
}
void handleFirebaseRecovery() {
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    if (!firebaseRecoveryActive) {
        return;
    }
    unsigned long now = millis();
    //  Recovery request tidak boleh dipanggil terus-menerus setiap iterasi loop.
    if (lastFirebaseRecoveryAttempt != 0 &&
        now - lastFirebaseRecoveryAttempt < FIREBASE_RECOVERY_RETRY_INTERVAL) {
        //  Jika Firebase tetap unhealthy terlalu lama, lakukan hard recovery.
        if (now - firebaseRecoveryStartedAt >= FIREBASE_HARD_RECOVERY_TIMEOUT &&
            firebaseRecoveryAttemptCount >= FIREBASE_HARD_RECOVERY_MIN_ATTEMPTS) {
            Serial.println();
            Serial.println("[RECOVERY] Firebase unhealthy terlalu lama");
            Serial.println("[RECOVERY] Hard recovery -> ESP.restart()");
            Serial.print("[RECOVERY] Duration : ");
            Serial.print(now - firebaseRecoveryStartedAt);
            Serial.println(" ms");
            Serial.print("[RECOVERY] Attempts : ");
            Serial.println(firebaseRecoveryAttemptCount);
            delay(100);
            ESP.restart();
        }
        return;
    }
    lastFirebaseRecoveryAttempt = now;
    firebaseRecoveryAttemptCount++;
    Serial.println("[RECOVERY] Firebase reconnect attempt...");
    Firebase.reconnectWiFi(true);
    //  Jangan langsung menganggap recovery berhasil.
    //  Status recovery baru dibersihkan setelah ada operasi Firebase yang benar-benar sukses.
    Serial.print("[RECOVERY] Attempt #");
    Serial.println(firebaseRecoveryAttemptCount);
}
//  PERSISTENT EVENT COUNTER
//  Counter disimpan di NVS ESP32 agar tidak kembali ke 1 setelah reboot/reset/power cycle.
Preferences eventPreferences;
const char *EVENT_COUNTER_NAMESPACE = "eventCounter";
const char *EVENT_COUNTER_KEY = "counter";
uint32_t eventCounter = 0;
void initializeEventCounter() {
    eventPreferences.begin(EVENT_COUNTER_NAMESPACE, false);
    eventCounter = eventPreferences.getUInt(EVENT_COUNTER_KEY, 0);
    Serial.println();
    Serial.println("[EVENT COUNTER] Persistent counter initialized");
    Serial.print("[EVENT COUNTER] Last stored value : ");
    Serial.println(eventCounter);
}
bool saveEventCounter() {
    if (!eventPreferences.isKey(EVENT_COUNTER_KEY)) {
        Serial.println("[EVENT COUNTER] Key counter belum ada, membuat key baru...");
    }
    size_t written = eventPreferences.putUInt(EVENT_COUNTER_KEY, eventCounter);
    Serial.print("[EVENT COUNTER] NVS write result : ");
    Serial.println(written);
    if (written != sizeof(eventCounter)) {
        Serial.println("[EVENT COUNTER] GAGAL menyimpan counter ke NVS");
        Serial.print("[EVENT COUNTER] Counter RAM : ");
        Serial.println(eventCounter);
        Serial.print("[EVENT COUNTER] NVS readback : ");
        uint32_t storedValue = eventPreferences.getUInt(EVENT_COUNTER_KEY, 0);
        Serial.println(storedValue);
        return false;
    }
    uint32_t storedValue = eventPreferences.getUInt(EVENT_COUNTER_KEY, 0);
    Serial.print("[EVENT COUNTER] NVS saved      : ");
    Serial.println(eventCounter);
    Serial.print("[EVENT COUNTER] NVS readback   : ");
    Serial.println(storedValue);
    if (storedValue != eventCounter) {
        Serial.println("[EVENT COUNTER] WARNING: NVS readback mismatch");
        return false;
    }
    return true;
}
//  MASTER DISCOVERY REGISTRY
//  Node A membaca IP Master dari Firebase, Tidak bergantung pada mDNS/DNS.
const unsigned long MASTER_REGISTRY_INTERVAL = 11000;
unsigned long lastMasterRegistryUpdate = 0;
void registerMasterToFirebase() {
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    FirebaseJson json;
    json.set("ip", WiFi.localIP().toString());
    json.set("port", 80);
    json.set("online", true);
    json.set("lastUpdate/.sv", "timestamp");
    unsigned long firebaseStart = millis();
    Serial.println("[FIREBASE TIMING] Discovery START");
    bool firebaseResult = Firebase.setJSON(fbdo, "/Network/Master", json);
    esp_task_wdt_reset();
    unsigned long firebaseDuration = millis() - firebaseStart;
    if (firebaseResult) {
        markFirebaseHealthy("master discovery");
        Serial.print("[FIREBASE TIMING] Discovery OK : ");
        Serial.print(firebaseDuration);
        Serial.println(" ms");
        Serial.print("[DISCOVERY] Master IP registered : ");
        Serial.println(WiFi.localIP());
    }
    else {
        Serial.print("[FIREBASE TIMING] Discovery FAIL : ");
        Serial.print(firebaseDuration);
        Serial.println(" ms");
        Serial.print("[DISCOVERY] Register gagal : ");
        Serial.println(fbdo.errorReason());
        requestFirebaseRecovery("Discovery gagal");
    }
}
void updateMasterRegistry() {
    if (millis() - lastMasterRegistryUpdate >= MASTER_REGISTRY_INTERVAL) {
        lastMasterRegistryUpdate = millis();
        beginFirebaseMaintenanceTimeout();
        registerMasterToFirebase();
        endFirebaseMaintenanceTimeout();
    }
}
//  HTTP SERVER
WebServer server(80);
//  KONFIGURASI SENSOR
#define NUM_SENSOR_A 6
#define NUM_SENSOR_B 4
//  PENDING QUEUE RETRY CONFIGURATION
#define MAX_PENDING_EVENTS 10
//  Dipertahankan sebagai konfigurasi kompatibilitas; retry aktual dibatasi 1 event per kesempatan.
#define MAX_RETRY_BATCH 3
//  FIREBASE RETRY QUEUE
//  Retry dilakukan secara non-blocking, Hanya 1 event diproses pada setiap interval retry.
//  Tujuan: tidak menghambat penerimaan Node A & B, menjaga urutan FIFO Queue hanya memulihkan History
#define FIREBASE_RETRY_INTERVAL 5000UL
unsigned long lastFirebaseRetry = 0;
//  MASTER DIAGNOSTICS UPDATE
#define MASTER_DIAGNOSTICS_INTERVAL 13000UL
unsigned long lastMasterDiagnosticsUpdate = 0;
//-- NODE DIAGNOSTICS
//  Node dianggap offline jika tidak menerima data, melewati batas waktu berikut.
#define NODE_DIAGNOSTICS_TIMEOUT 15000UL
//  Waktu terakhir Master menerima data dari Node A.
unsigned long lastNodeAReceiveAt = 0;
//  Waktu terakhir Master menerima data dari Node B.
unsigned long lastNodeBReceiveAt = 0;
//  Jumlah event yang diterima dari masing-masing node.
uint32_t diagnosticNodeAReceiveCount = 0;
uint32_t diagnosticNodeBReceiveCount = 0;
//  Timestamp Unix (ms) saat event terakhir diterima.
uint64_t diagnosticNodeALastReceiveTimestamp = 0;
uint64_t diagnosticNodeBLastReceiveTimestamp = 0;
//  Penanda apakah node sudah pernah mengirim data.
bool diagnosticNodeAHasData = false;
bool diagnosticNodeBHasData = false;
//  SENSOR INGRESS QUEUE
//  Semua event baru dari Node A dan Node B masuk ke satu ring buffer bersama.
//  Tujuan: mencegah paket sensor tertimpa ketika Master sedang menjalankan operasi blocking Firebase.
//  Node A dan Node B diperlakukan identik pada level ingress/scheduler.
#define MAX_SENSOR_INGRESS_EVENTS 32
#define HTTP_DRAIN_MAX_REQUESTS 4
struct SensorIngressEvent {
    uint8_t nodeId;
    uint8_t sensorCount;
    uint32_t receivedAtMillis;
    char mac[18];
    float debu[NUM_SENSOR_A];
    float cahaya[NUM_SENSOR_A];
};
SensorIngressEvent sensorIngressQueue[MAX_SENSOR_INGRESS_EVENTS];
volatile uint8_t sensorIngressHead = 0;
volatile uint8_t sensorIngressTail = 0;
volatile uint8_t sensorIngressCount = 0;
portMUX_TYPE sensorIngressMux = portMUX_INITIALIZER_UNLOCKED;
uint32_t diagnosticSensorIngressDropCount = 0;
unsigned long lastSensorReceiveAt = 0;
//  PUBLISH RECOVERY STATE
//  1 = Realtime + History belum lengkap, retry dimulai dari Realtime.
//  2 = Realtime sudah tersedia, retry hanya memulihkan History.
const uint8_t PENDING_STAGE_REALTIME_AND_HISTORY = 1;
const uint8_t PENDING_STAGE_HISTORY_ONLY = 2;
uint8_t lastPublishRecoveryStage = 0;
//  SENSOR INGRESS QUEUE HELPERS
bool enqueueSensorIngressEvent(const void *eventPtr) {
    const SensorIngressEvent &event = *static_cast<const SensorIngressEvent *>(eventPtr);
    bool accepted = false;
    portENTER_CRITICAL(&sensorIngressMux);
    if (sensorIngressCount < MAX_SENSOR_INGRESS_EVENTS) {
        sensorIngressQueue[sensorIngressHead] = event;
        sensorIngressHead = (sensorIngressHead + 1) % MAX_SENSOR_INGRESS_EVENTS;
        sensorIngressCount++;
        accepted = true;
    }
    portEXIT_CRITICAL(&sensorIngressMux);
    if (!accepted) {
        diagnosticSensorIngressDropCount++;
        Serial.println("[SENSOR QUEUE] WARNING : Ingress queue penuh, event ditolak");
        Serial.print("[SENSOR QUEUE] Drop count : ");
        Serial.println(diagnosticSensorIngressDropCount);
        return false;
    }
    lastSensorReceiveAt = event.receivedAtMillis;
    return true;
}
bool dequeueSensorIngressEvent(void *eventPtr) {
    SensorIngressEvent &event = *static_cast<SensorIngressEvent *>(eventPtr);
    bool available = false;
    portENTER_CRITICAL(&sensorIngressMux);
    if (sensorIngressCount > 0) {
        event = sensorIngressQueue[sensorIngressTail];
        sensorIngressTail = (sensorIngressTail + 1) % MAX_SENSOR_INGRESS_EVENTS;
        sensorIngressCount--;
        available = true;
    }
    portEXIT_CRITICAL(&sensorIngressMux);
    return available;
}
uint8_t getSensorIngressCount() {
    uint8_t count;
    portENTER_CRITICAL(&sensorIngressMux);
    count = sensorIngressCount;
    portEXIT_CRITICAL(&sensorIngressMux);
    return count;
}
bool sensorIngressHasData() {
    return getSensorIngressCount() > 0;
}
void markSensorIngressDiagnostics(const void *eventPtr) {
    const SensorIngressEvent &event = *static_cast<const SensorIngressEvent *>(eventPtr);
    if (event.nodeId == 1) {
        lastNodeAReceiveAt = event.receivedAtMillis;
        diagnosticNodeAReceiveCount++;
        diagnosticNodeAHasData = true;
        if (event.receivedAtMillis > 0) {
            time_t now = time(nullptr);
            if (now >= 1700000000) {
                diagnosticNodeALastReceiveTimestamp = (uint64_t)now * 1000ULL;
            } else {
                diagnosticNodeALastReceiveTimestamp = 0;
            }
        }
    }
    else if (event.nodeId == 2) {
        lastNodeBReceiveAt = event.receivedAtMillis;
        diagnosticNodeBReceiveCount++;
        diagnosticNodeBHasData = true;
        time_t now = time(nullptr);
        if (now >= 1700000000) {
            diagnosticNodeBLastReceiveTimestamp = (uint64_t)now * 1000ULL;
        } else {
            diagnosticNodeBLastReceiveTimestamp = 0;
        }
    }
}
void processNextSensorIngressEvent();
struct PendingEvent {
    bool valid;
    uint32_t queuedAtMillis;
    uint64_t eventTimestamp;
    uint8_t nodeId;
    uint8_t sensorCount;
    uint8_t publishStage;
    String nodeLabel;
    String mac;
    String ruangan;
    String eventId;
    float debu[NUM_SENSOR_A];
    float cahaya[NUM_SENSOR_A];
};
PendingEvent pendingQueue[MAX_PENDING_EVENTS];
uint8_t pendingQueueCount = 0;
//  PERSISTENT PENDING QUEUE
Preferences queuePreferences;
const char *QUEUE_NAMESPACE = "pendingQueue";
const char *QUEUE_COUNT_KEY = "count";
bool queueStorageReady = false;
//  PERSISTENT QUEUE FUNCTION PROTOTYPES
void clearPendingEventSlot(PendingEvent &event);
bool savePendingEventToStorage(uint8_t index);
void removePendingEventFromStorage(uint8_t index);
bool loadPendingEventFromStorage(uint8_t index);
//  CLEAR PENDING EVENT SLOT
void clearPendingEventSlot(PendingEvent &event) {
    event.valid = false;
    event.queuedAtMillis = 0;
    event.eventTimestamp = 0;
    event.nodeId = 0;
    event.sensorCount = 0;
    event.publishStage = 0;
    event.nodeLabel = "";
    event.mac = "";
    event.ruangan = "";
    event.eventId = "";
    for (
        int i = 0;
        i < NUM_SENSOR_A;
        i++) {
            event.debu[i] = 0.0f;
            event.cahaya[i] = 0.0f;
    }
}
//  Initialize Pending Queue
void initializePendingQueue() {
    //  OPEN PERSISTENT STORAGE
    if (!queuePreferences.begin(QUEUE_NAMESPACE, false)) {
        Serial.println("[QUEUE] ERROR : Gagal membuka persistent storage");
        queueStorageReady = false;
        pendingQueueCount = 0;
        return;
    }
    queueStorageReady = true;
    //  READ STORED QUEUE COUNT
    //  Record Queue dari firmware sebelum publish-stage diperkenalkan dianggap
    //  History-only agar Realtime terbaru tidak tertimpa oleh event lama.
    uint8_t storedCount = queuePreferences.getUChar(QUEUE_COUNT_KEY, 0);
    if (storedCount > MAX_PENDING_EVENTS) {
        Serial.println("[QUEUE] WARNING : Stored queue count tidak valid");
        storedCount = 0;
        queuePreferences.putUChar(QUEUE_COUNT_KEY, 0);
    }
    //  CLEAR RAM QUEUE
    for (
        int i = 0;
        i < MAX_PENDING_EVENTS;
        i++) {
            clearPendingEventSlot(pendingQueue[i]);
    }
    //  RESTORE EVENTS
    uint8_t restoredCount = 0;
    for (
        int i = 0;
        i < storedCount;
        i++)
    {
        PendingEvent restoredEvent;
        clearPendingEventSlot(restoredEvent);
        //  Load langsung ke temporary object
        String prefix = "e" + String(i);
        if (!queuePreferences.getBool((prefix + "v").c_str(), false)) {
            continue;
        }
        restoredEvent.valid = true;
        restoredEvent.queuedAtMillis = queuePreferences.getUInt((prefix + "q").c_str(), 0);
        restoredEvent.eventTimestamp = queuePreferences.getULong64((prefix + "t").c_str(), 0);
        restoredEvent.nodeId = queuePreferences.getUChar((prefix + "n").c_str(), 0);
        restoredEvent.sensorCount = queuePreferences.getUChar((prefix + "s").c_str(), 0);
        restoredEvent.publishStage = queuePreferences.getUChar((prefix + "p").c_str(), PENDING_STAGE_HISTORY_ONLY);
        restoredEvent.nodeLabel = queuePreferences.getString((prefix + "l").c_str(), "");
        restoredEvent.mac = queuePreferences.getString((prefix + "m").c_str(), "");
        restoredEvent.ruangan = queuePreferences.getString((prefix + "r").c_str(), "");
        restoredEvent.eventId = queuePreferences.getString((prefix + "i").c_str(), "");
        for (
            int sensor = 0;
            sensor < NUM_SENSOR_A;
            sensor++) {
                restoredEvent.debu[sensor] = queuePreferences.getFloat((prefix + "d" + String(sensor)).c_str(), 0.0f);
                restoredEvent.cahaya[sensor] = queuePreferences.getFloat((prefix + "c" + String(sensor)).c_str(), 0.0f);
        }
        //  COMPACT KE INDEX YANG BENAR
        pendingQueue[restoredCount] = restoredEvent;
        restoredCount++;
        if (restoredCount >= MAX_PENDING_EVENTS) {
            break;
        }
    }
    //  UPDATE RAM QUEUE COUNT
    pendingQueueCount = restoredCount;
    //  NORMALIZE STORAGE COUNT
    queuePreferences.putUChar(QUEUE_COUNT_KEY, pendingQueueCount);
    //  DIAGNOSTIC
    Serial.println();
    Serial.println("[QUEUE] Persistent Pending Queue initialized");
    Serial.print("[QUEUE] Capacity : ");
    Serial.println(MAX_PENDING_EVENTS);
    Serial.print("[QUEUE] Restored : ");
    Serial.print(pendingQueueCount);
    Serial.println(" pending event(s)");
    for (
        int i = 0;
        i < pendingQueueCount;
        i++) {
            Serial.print("[QUEUE] Restored #");
            Serial.print(i + 1);
            Serial.print(" : ");
            Serial.print(pendingQueue[i].eventId);
            Serial.print(" (stage=");
            Serial.print(pendingQueue[i].publishStage);
            Serial.println(")");
    }
}
bool savePendingEventToStorage(uint8_t index) {
    if (!queueStorageReady || index >= MAX_PENDING_EVENTS) {
        return false;
    }
    PendingEvent &event = pendingQueue[index];
    if (!event.valid) {
        return false;
    }
    String prefix = "e" + String(index);
    queuePreferences.putBool((prefix + "v").c_str(), true);
    queuePreferences.putUInt((prefix + "q").c_str(), event.queuedAtMillis);
    queuePreferences.putULong64((prefix + "t").c_str(), event.eventTimestamp);
    queuePreferences.putUChar((prefix + "n").c_str(), event.nodeId);
    queuePreferences.putUChar((prefix + "s").c_str(), event.sensorCount);
    queuePreferences.putUChar((prefix + "p").c_str(), event.publishStage);
    queuePreferences.putString((prefix + "l").c_str(), event.nodeLabel);
    queuePreferences.putString((prefix + "m").c_str(), event.mac);
    queuePreferences.putString((prefix + "r").c_str(), event.ruangan);
    queuePreferences.putString((prefix + "i").c_str(), event.eventId);
    for (
        int i = 0;
        i < NUM_SENSOR_A;
        i++)
    {
        queuePreferences.putFloat((prefix + "d" + String(i)).c_str(), event.debu[i]);
        queuePreferences.putFloat((prefix + "c" + String(i)).c_str(), event.cahaya[i]);
    }
    return true;
}
void removePendingEventFromStorage(uint8_t index) {
    if (!queueStorageReady || index >= MAX_PENDING_EVENTS) {
        return;
    }
    String prefix = "e" + String(index);
    queuePreferences.remove((prefix + "v").c_str());
    queuePreferences.remove((prefix + "q").c_str());
    queuePreferences.remove((prefix + "t").c_str());
    queuePreferences.remove((prefix + "n").c_str());
    queuePreferences.remove((prefix + "s").c_str());
    queuePreferences.remove((prefix + "p").c_str());
    queuePreferences.remove((prefix + "l").c_str());
    queuePreferences.remove((prefix + "m").c_str());
    queuePreferences.remove((prefix + "r").c_str());
    queuePreferences.remove((prefix + "i").c_str());
    for (
        int i = 0;
        i < NUM_SENSOR_A;
        i++) {
            queuePreferences.remove((prefix + "d" + String(i)).c_str());
            queuePreferences.remove((prefix + "c" + String(i)).c_str());
    }
}
bool loadPendingEventFromStorage(uint8_t index) {
    if (!queueStorageReady || index >= MAX_PENDING_EVENTS) {
        return false;
    }
    String prefix = "e" + String(index);
    if (!queuePreferences.getBool((prefix + "v").c_str(), false)) {
        return false;
    }
    PendingEvent &event = pendingQueue[index];
    clearPendingEventSlot(event);
    event.valid = true;
    event.queuedAtMillis = queuePreferences.getUInt((prefix + "q").c_str(), 0);
    event.eventTimestamp = queuePreferences.getULong64((prefix + "t").c_str(), 0);
    event.nodeId = queuePreferences.getUChar((prefix + "n").c_str(), 0);
    event.sensorCount = queuePreferences.getUChar((prefix + "s").c_str(), 0);
    event.publishStage = queuePreferences.getUChar((prefix + "p").c_str(), PENDING_STAGE_HISTORY_ONLY);
    event.nodeLabel =queuePreferences.getString((prefix + "l").c_str(), "");
    event.mac = queuePreferences.getString((prefix + "m").c_str(), "");
    event.ruangan = queuePreferences.getString((prefix + "r").c_str(), "");
    event.eventId = queuePreferences.getString((prefix + "i").c_str(), "");
    for (
        int i = 0;
        i < NUM_SENSOR_A;
        i++) {
            event.debu[i] = queuePreferences.getFloat((prefix + "d" + String(i)).c_str(), 0.0f);
            event.cahaya[i] = queuePreferences.getFloat((prefix + "c" + String(i)).c_str(), 0.0f);
    }
    return true;
}
void printPendingQueueStatus() {
    Serial.println();
    Serial.println("[QUEUE] Pending Event Status");
    Serial.print("[QUEUE] Count : ");
    Serial.print(pendingQueueCount);
    Serial.print(" / ");
    Serial.println(MAX_PENDING_EVENTS);
}
bool enqueuePendingEvent(uint8_t nodeId, uint8_t sensorCount,
    const char *nodeLabel, const String &mac, const String &ruangan,
    const String &eventId, uint64_t eventTimestamp, uint8_t publishStage,
    FirebaseJson &dataJson) {
    bool queueWasFull = pendingQueueCount >= MAX_PENDING_EVENTS;
    String droppedEventId = "";
    //  Jika Queue penuh, buang event paling lama agar event terbaru tetap
    //  memiliki kesempatan masuk ke Queue.
    if (queueWasFull) {
        droppedEventId = pendingQueue[0].eventId;
        Serial.println();
        Serial.println("[QUEUE] Queue penuh - drop oldest");
        Serial.print("[QUEUE] Event terlama dibuang : ");
        Serial.println(droppedEventId);
        //  GESER FIFO: event #2 menjadi #1, dan seterusnya.
        for (
            uint8_t i = 0;
            i < MAX_PENDING_EVENTS - 1;
            i++
        ) {
            pendingQueue[i] = pendingQueue[i + 1];
        }
        //  Slot terakhir akan diisi event terbaru.
        clearPendingEventSlot(pendingQueue[MAX_PENDING_EVENTS - 1]);
    }
    uint8_t targetIndex = queueWasFull
        ? (MAX_PENDING_EVENTS - 1)
        : pendingQueueCount;
    PendingEvent &event = pendingQueue[targetIndex];
    //  RESET SLOT
    clearPendingEventSlot(event);
    //  IDENTITAS EVENT
    event.nodeId = nodeId;
    event.sensorCount = sensorCount;
    event.nodeLabel = String(nodeLabel);
    event.mac = mac;
    event.ruangan = ruangan;
    event.eventId = eventId;
    event.eventTimestamp = eventTimestamp;
    event.publishStage = publishStage;
    event.queuedAtMillis = millis();
    //  SALIN PAYLOAD SENSOR
    FirebaseJsonData result;
    for (
        int i = 0;
        i < sensorCount;
        i++) {
        String path = "debu/S" + String(i);
        dataJson.get(result, path);
        if (result.success) {
            event.debu[i] = result.floatValue;
        }
        path = "cahaya/S" + String(i);
        dataJson.get(result, path);
        if (result.success) {
            event.cahaya[i] = result.floatValue;
        }
    }
    //  VALIDASI EVENT
    event.valid = true;
    //  Simpan payload event ke persistent storage.
    //  Jika Queue penuh, seluruh urutan Queue disimpan ulang agar
    //  persistent storage mengikuti urutan FIFO baru.
    bool storageOK = true;
    if (queueStorageReady) {
        if (queueWasFull) {
            for (
                uint8_t i = 0;
                i < MAX_PENDING_EVENTS;
                i++
            ) {
                if (!savePendingEventToStorage(i)) {
                    storageOK = false;
                }
            }
        }
        else {
            if (!savePendingEventToStorage(targetIndex)) {
                storageOK = false;
            }
        }
    }
    else {
        storageOK = false;
    }
    if (!storageOK) {
        Serial.println("[QUEUE] ERROR : Sinkronisasi persistent storage gagal");
        //  Batalkan event terbaru secara RAM jika storage belum siap.
        //  Untuk Queue penuh, urutan RAM dikembalikan dari storage hanya
        //  pada reboot berikutnya; karena itu event terbaru tidak boleh
        //  dilaporkan sebagai berhasil disimpan.
        clearPendingEventSlot(event);
        if (queueWasFull) {
            Serial.println("[QUEUE] WARNING : Queue penuh tetap dipertahankan di RAM");
        }
        return false;
    }
    //  Event baru resmi masuk Queue.
    if (!queueWasFull) {
        pendingQueueCount++;
    }
    else {
        pendingQueueCount = MAX_PENDING_EVENTS;
    }
    queuePreferences.putUChar(QUEUE_COUNT_KEY, pendingQueueCount);
    Serial.println();
    if (queueWasFull) {
        Serial.println("[QUEUE] Event terbaru menggantikan event terlama");
        Serial.print("[QUEUE] Event baru  : ");
        Serial.println(event.eventId);
        Serial.print("[QUEUE] Event dibuang: ");
        Serial.println(droppedEventId);
    }
    else {
        Serial.println("[QUEUE] Event masuk Pending Queue");
    }
    Serial.print("[QUEUE] Node      : ");
    Serial.println(event.nodeLabel);
    Serial.print("[QUEUE] Event ID  : ");
    Serial.println(event.eventId);
    Serial.print("[QUEUE] Queue     : ");
    Serial.print(pendingQueueCount);
    Serial.print(" / ");
    Serial.println(MAX_PENDING_EVENTS);
    return true;
}
//  RETRY PENDING EVENT -> KONSISTENSI EVENT
//  Queue memulihkan bagian event yang belum lengkap. Realtime dipulihkan lebih
//  dahulu bila event belum pernah berhasil menulis Realtime; setelah itu History.
//  Queue tidak boleh mengalahkan event sensor terbaru karena scheduler selalu mendahulukan jalur sensor.
//  FIFO: pendingQueue[0] = event paling lama.
//  Jika History berhasil: event akan dihapus oleh processPendingQueue()
//  Jika History gagal: event tetap berada di Queue.
bool retryPendingEvent(uint8_t queueIndex) {
    //  VALIDASI INDEX
    if (queueIndex >= pendingQueueCount) {
        Serial.println("[QUEUE] GAGAL : Queue index tidak valid");
        return false;
    }
    //  AMBIL EVENT DARI QUEUE
    PendingEvent &event = pendingQueue[queueIndex];
    if (!event.valid) {
        Serial.println("[QUEUE] GAGAL : Event Queue tidak valid");
        return false;
    }
    //  DIAGNOSTIC
    Serial.println();
    Serial.println("[QUEUE] Retry Pending Event");
    Serial.print("[QUEUE] Node        : ");
    Serial.println(event.nodeLabel);
    Serial.print("[QUEUE] Event ID    : ");
    Serial.println(event.eventId);
    Serial.print("[QUEUE] Timestamp   : ");
    Serial.println(event.eventTimestamp);
    String realtimePath;
    String historyPath;
    if (event.nodeId == 1) {
        realtimePath = "/Realtime/NodeA";
        historyPath = "/sensor_logs/NodeA/";
    }
    else if (event.nodeId == 2) {
        realtimePath = "/Realtime/NodeB";
        historyPath = "/sensor_logs/NodeB/";
    }
    else {
        Serial.println("[QUEUE] GAGAL : Node ID tidak dikenal");
        return false;
    }
    historyPath += event.eventId;
    FirebaseJson dataJson;
    dataJson.set("nodeId", event.nodeId);
    dataJson.set("mac", event.mac);
    dataJson.set("ruangan", event.ruangan);
    for (uint8_t i = 0; i < event.sensorCount; i++) {
        dataJson.set("debu/S" + String(i), event.debu[i]);
        dataJson.set("cahaya/S" + String(i), event.cahaya[i]);
    }
    float rataDebu = average(event.debu, event.sensorCount);
    float rataLux = average(event.cahaya, event.sensorCount);
    dataJson.set("debu/rata", rataDebu);
    dataJson.set("cahaya/rata", rataLux);
    dataJson.set("keterangan", getStatus(rataDebu, rataLux));
    //  Bila Realtime gagal pada event asli, retry dimulai dari Realtime.
    if (event.publishStage == PENDING_STAGE_REALTIME_AND_HISTORY) {
        Serial.println("[QUEUE] Stage : Realtime -> History");
        Serial.print("[QUEUE] Menulis Realtime : ");
        Serial.println(realtimePath);
        if (!Firebase.setJSON(fbdo, realtimePath, dataJson)) {
            esp_task_wdt_reset();
            requestFirebaseRecovery("Pending Realtime retry gagal");
            diagnosticRetryFailure++;
            diagnosticLastFailureReason = fbdo.errorReason();
            Serial.print("[QUEUE] Retry Realtime GAGAL : ");
            Serial.println(fbdo.errorReason());
            return false;
        }
        esp_task_wdt_reset();
        diagnosticRealtimeSuccess++;
        Serial.println("[QUEUE] Retry Realtime : OK");
        //  Setelah Realtime berhasil, status event berubah menjadi History-only.
        event.publishStage = PENDING_STAGE_HISTORY_ONLY;
        if (queueStorageReady) {
            savePendingEventToStorage(queueIndex);
        }
    }
    //  History ditulis setelah Realtime tersedia.
    FirebaseJson historyJson;
    historyJson.set("nodeId", event.nodeId);
    historyJson.set("mac", event.mac);
    historyJson.set("ruangan", event.ruangan);
    for (uint8_t i = 0; i < event.sensorCount; i++) {
        historyJson.set("debu/S" + String(i), event.debu[i]);
        historyJson.set("cahaya/S" + String(i), event.cahaya[i]);
    }
    historyJson.set("debu/rata", rataDebu);
    historyJson.set("cahaya/rata", rataLux);
    historyJson.set("keterangan", getStatus(rataDebu, rataLux));
    historyJson.set("waktu", event.eventTimestamp);
    historyJson.set("eventId", event.eventId);
    Serial.print("[QUEUE] Menulis History : ");
    Serial.println(historyPath);
    if (!Firebase.setJSON(fbdo, historyPath, historyJson)) {
        esp_task_wdt_reset();
        requestFirebaseRecovery("Pending History retry gagal");
        diagnosticRetryFailure++;
        diagnosticLastFailureReason = fbdo.errorReason();
        Serial.print("[QUEUE] Retry History GAGAL : ");
        Serial.println(fbdo.errorReason());
        if (queueStorageReady) {
            savePendingEventToStorage(queueIndex);
        }
        return false;
    }
    esp_task_wdt_reset();
    markFirebaseHealthy("pending history retry");
    Serial.println("[QUEUE] Retry History : OK");
    diagnosticRetrySuccess++;
    return true;
}
volatile bool adaDataNodeA = false;
volatile bool adaDataNodeB = false;
//  PROCESS PENDING QUEUE: Satu event diproses pada satu kesempatan retry.
//  FIFO: pendingQueue[0] = event tertua. Event dipulihkan mulai dari tahap
//  publish terakhir yang gagal agar tidak membuang prioritas event sensor baru.
//  Jika retry gagal: batch langsung dihentikan, event tetap berada di Queue.
//  Jika retry berhasil: event dihapus dari RAM Queue,event berikutnya digeser ke depan, persistent storage diperbarui.
void processPendingQueue() {
    //  Retry hanya boleh dilakukan setiap interval.
    //  Sensor selalu diperiksa lebih dahulu pada loop; Queue hanyalah background task.
    if (millis() - lastFirebaseRetry < FIREBASE_RETRY_INTERVAL) {
        return;
    }
    lastFirebaseRetry = millis();
    //  Tidak ada event yang perlu diretry
    if (pendingQueueCount <= 0) {
        return;
    }
    //  Firebase membutuhkan Wi-Fi
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    //  Pending Queue adalah jalur background dengan prioritas paling rendah.
    //  Jangan retry ketika jalur sensor baru saja aktif.
    if (millis() - lastSensorProcessAt < PENDING_QUEUE_PRIORITY_GUARD_MS) {
        return;
    }
    //  Jika ada event sensor baru yang menunggu, sensor tetap memiliki prioritas
    //  yang sama dan retry Queue ditunda ke iterasi berikutnya.
    if (sensorIngressHasData()) {
        return;
    }
    //  Receive grace berlaku global untuk Node A dan Node B.
    const unsigned long SENSOR_RECEIVE_GRACE_MS = 250;
    if (lastSensorReceiveAt != 0 &&
        millis() - lastSensorReceiveAt < SENSOR_RECEIVE_GRACE_MS) {
        return;
    }
    //  RETRY HANYA 1 EVENT DALAM SATU KESEMPATAN
    Serial.println();
    Serial.println("[QUEUE] Retry event mulai");
    Serial.print("[QUEUE] Pending : ");
    Serial.println(pendingQueueCount);
    //  Event paling lama / FIFO
    beginFirebaseMaintenanceTimeout();
    bool success = retryPendingEvent(0);
    esp_task_wdt_reset();
    endFirebaseMaintenanceTimeout();
    //  RETRY GAGAL
    if (!success) {
        Serial.println("[QUEUE] Retry gagal");
        Serial.println("[QUEUE] Event tetap berada di Queue");
        return;
    }
    //  RETRY BERHASIL
    Serial.println("[QUEUE] Event berhasil dipulihkan");
    //  GESER QUEUE FIFO
    for (
        uint8_t i = 0;
        i < pendingQueueCount - 1;
        i++
    ) {
        pendingQueue[i] = pendingQueue[i + 1];
    }
    //  KURANGI JUMLAH QUEUE
    pendingQueueCount--;
    //  CLEAR SLOT TERAKHIR
    clearPendingEventSlot(pendingQueue[pendingQueueCount]);
    //  UPDATE PERSISTENT QUEUE
    if (queueStorageReady) {
        //  Simpan ulang event yang masih tersisa
        for (
            uint8_t i = 0;
            i < pendingQueueCount;
            i++
        ) {
            savePendingEventToStorage(i);
        }
        //  Hapus slot persistent yang sudah kosong
        removePendingEventFromStorage(pendingQueueCount);
        //  Simpan jumlah queue terbaru
        queuePreferences.putUChar(QUEUE_COUNT_KEY, pendingQueueCount);
        Serial.println("[QUEUE] Persistent Queue updated");
    }
    Serial.print("[QUEUE] Sisa Pending : ");
    Serial.println(pendingQueueCount);
}
//  STRUKTUR DATA NODE A: Node A diterima melalui HTTP
typedef struct {
    uint8_t nodeId;
    float debu[NUM_SENSOR_A];
    float cahaya[NUM_SENSOR_A];
} PacketNodeA;
PacketNodeA nodeA;
//  STRUKTUR DATA NODE B: Node B diterima melalui ESP-NOW
typedef struct {
    uint8_t nodeId;
    float debu[NUM_SENSOR_B];
    float cahaya[NUM_SENSOR_B];
} PacketNodeB;
PacketNodeB nodeB;
//  STATUS DATA
//  Flag aktivitas Node A/Node B dipertahankan selama event sedang diproses.
//  Scheduler utama menggunakan Sensor Ingress Queue sebagai sumber prioritas.
//  IDENTITAS PENGIRIM: Node A menggunakan Wi-Fi/HTTP, MAC akan diambil dari WiFi.macAddress() Node A
//  yang dikirim dalam payload pada pengembangan berikutnya. Untuk tahap sekarang digunakan identitas HTTP.
String macNodeA = "HTTP-WIFI";
//  Node B menggunakan ESP-NOW
String macNodeB = "";
//  CALLBACK ESP-NOW KHUSUS NODE B
void OnDataRecv(const esp_now_recv_info_t *recvInfo,
    const uint8_t *incomingData, int len) {
    //  CALLBACK HARUS RINGAN. Tidak ada Serial/String/Firebase di callback.
    if (len != sizeof(PacketNodeB)) {
        diagnosticSensorIngressDropCount++;
        return;
    }
    PacketNodeB packet;
    memcpy(&packet, incomingData, sizeof(PacketNodeB));
    if (packet.nodeId != 2) {
        diagnosticSensorIngressDropCount++;
        return;
    }
    SensorIngressEvent event;
    memset(&event, 0, sizeof(event));
    event.nodeId = packet.nodeId;
    event.sensorCount = NUM_SENSOR_B;
    event.receivedAtMillis = millis();
    memcpy(event.debu, packet.debu, sizeof(packet.debu));
    memcpy(event.cahaya, packet.cahaya, sizeof(packet.cahaya));
    snprintf(event.mac, sizeof(event.mac),
        "%02X:%02X:%02X:%02X:%02X:%02X",
        recvInfo->src_addr[0], recvInfo->src_addr[1],
        recvInfo->src_addr[2], recvInfo->src_addr[3],
        recvInfo->src_addr[4], recvInfo->src_addr[5]);
    markSensorIngressDiagnostics(&event);
    if (!enqueueSensorIngressEvent(&event)) {
        return;
    }
}
//  HITUNG RATA-RATA
float average(float data[], int jumlah) {
    float total = 0;
    for (int i = 0; i < jumlah; i++) {
        total += data[i];
    }
    return total / jumlah;
}
//  STATUS RUANGAN
String getStatus(float rataDebu, float rataLux) {
    if (rataDebu > 55 || rataLux < 300) {
        return "TIDAK NORMAL";
    }
    return "NORMAL";
}
//  NODE DATA PUBLISH TERKENDALI.
//  Satu event diproses sebagai Realtime -> History dengan rollback bila tahap kedua gagal.
//  Firebase Realtime selalu diprioritaskan, tetapi konsistensi History/Realtime tetap dijaga.
String createEventId(uint8_t nodeId) {
    //  Naikkan counter untuk event baru
    eventCounter++;
    //  Simpan segera ke NVS. Dengan demikian nomor event sudah persistent sebelum event tersebut dipublikasikan ke Firebase.
    if (!saveEventCounter()) {
        Serial.println(
            "[EVENT COUNTER] WARNING: "
            "Counter gagal disimpan ke NVS");
    }
    String eventId = "evt-";
    eventId += String(nodeId);
    eventId += "-";
    //  millis() tetap dipertahankan sebagai bagian identifikasi tambahan, bukan sebagai dasar urutan.
    eventId += String(millis());
    eventId += "-";
    //  Counter persistent Master
    eventId += String(eventCounter);
    eventId += "-";
    //  Random component untuk memperkuat uniqueness
    eventId += String(esp_random(), HEX);
    Serial.print("[EVENT COUNTER] New event : ");
    Serial.println(eventCounter);
    Serial.print("[EVENT ID] ");
    Serial.println(eventId);
    return eventId;
}
bool publishNodeData(const String &nodePath, const String &historyPath,
    FirebaseJson &dataJson, const String &eventId, uint64_t eventTimestamp,
    uint8_t sensorCount, const char *nodeLabel) {
        //  NORMALISASI PATH
        String realtimeBase = nodePath;
        if (realtimeBase.startsWith("/")) {
            realtimeBase.remove(0, 1);
        }
        String historyBase = historyPath;
        if (historyBase.startsWith("/")) {
            historyBase.remove(0, 1);
        }
        //  Event history SELALU berada pada child unik.
        historyBase += "/";
        historyBase += eventId;
        //  DEBUG INFORMATION
        Serial.println();
        Serial.println("[FIREBASE] Publish mulai");
        Serial.print("[FIREBASE] Node        : ");
        Serial.println(nodeLabel);
        Serial.print("[FIREBASE] Event ID    : ");
        Serial.println(eventId);
        Serial.print("[FIREBASE] Realtime    : ");
        Serial.println("/" + realtimeBase);
        Serial.print("[FIREBASE] History     : ");
        Serial.println("/" + historyBase);
        //  Reset status recovery event sebelum publish event baru.
        lastPublishRecoveryStage = 0;
        //  1. TULIS REALTIME TERLEBIH DAHULU
        //  Realtime adalah jalur prioritas karena website membutuhkan kondisi terbaru node.
        //  History tetap dipertahankan sebagai event permanen setelah Realtime berhasil.
        Serial.println("[FIREBASE] Menulis Realtime (PRIORITAS)...");
        if (!Firebase.setJSON(fbdo, "/" + realtimeBase, dataJson)) {
            Serial.print("[REALTIME] GAGAL : ");
            Serial.println(fbdo.errorReason());
            diagnosticRealtimeFailure++;
            diagnosticFirebaseFailure++;
            diagnosticLastFirebaseFailureAt = millis();
            diagnosticLastFailureReason = fbdo.errorReason();
            requestFirebaseRecovery("Realtime sensor gagal");
            lastPublishRecoveryStage = PENDING_STAGE_REALTIME_AND_HISTORY;
            Serial.println("[CONSISTENCY] Realtime gagal. Event masuk Pending Queue untuk retry Realtime -> History.");
            return false;
        }
        esp_task_wdt_reset();
        Serial.println("[REALTIME] OK");
        diagnosticRealtimeSuccess++;
        //  2. BANGUN HISTORY JSON SETELAH REALTIME BERHASIL
        FirebaseJson historyJson;
        FirebaseJsonData result;
        //  Metadata
        dataJson.get(result, "nodeId");
        historyJson.set("nodeId", result.intValue);
        dataJson.get(result, "mac");
        historyJson.set("mac", result.stringValue);
        dataJson.get(result, "ruangan");
        historyJson.set("ruangan", result.stringValue);
        //  Sensor
        for (int i = 0; i < sensorCount; i++) {
            String path = "debu/S" + String(i);
            dataJson.get(result, path);
            historyJson.set(path, result.floatValue);
            path = "cahaya/S" + String(i);
            dataJson.get(result, path);
            historyJson.set(path, result.floatValue);
        }
        //  Rata-rata
        dataJson.get(result, "debu/rata");
        historyJson.set("debu/rata", result.floatValue);
        dataJson.get(result, "cahaya/rata");
        historyJson.set("cahaya/rata", result.floatValue);
        //  Status
        dataJson.get(result, "keterangan");
        historyJson.set("keterangan", result.stringValue);
        //  Timestamp
        historyJson.set("waktu", eventTimestamp);
        //  Event ID
        historyJson.set("eventId", eventId);
        //  WRITE HISTORY
        Serial.println("[FIREBASE] Menulis History...");
        if (!Firebase.setJSON(fbdo, "/" + historyBase, historyJson)) {
            Serial.print("[HISTORY] GAGAL : ");
            Serial.println(fbdo.errorReason());
            diagnosticHistoryFailure++;
            diagnosticFirebaseFailure++;
            diagnosticLastFirebaseFailureAt = millis();
            diagnosticLastFailureReason = fbdo.errorReason();
            requestFirebaseRecovery("History sensor gagal");
            //  Realtime tetap dipertahankan karena sudah berhasil dikirim.
            //  Hanya History yang masuk Pending Queue untuk dipulihkan pada retry berikutnya.
            lastPublishRecoveryStage = PENDING_STAGE_HISTORY_ONLY;
            Serial.println("[CONSISTENCY] Realtime OK, History gagal.");
            Serial.println("[CONSISTENCY] Realtime tetap dipertahankan.");
            Serial.println("[CONSISTENCY] History masuk Pending Queue untuk retry.");
            return false;
        }
        esp_task_wdt_reset();
        Serial.println("[HISTORY] OK");
        diagnosticHistorySuccess++;
        //  EVENT BERHASIL PENUH: Realtime + History sudah sama-sama berhasil.
        diagnosticFirebaseSuccess++;
        diagnosticLastFirebaseSuccessAt = millis();
        time_t publishNow = time(nullptr);
        if (publishNow >= 1700000000) {
            diagnosticLastFirebasePublishTimestamp = (uint64_t)publishNow * 1000ULL;
        }
        else {
            diagnosticLastFirebasePublishTimestamp = 0;
        }
        markFirebaseHealthy("publish sensor");
        lastPublishRecoveryStage = 0;
        //  FINAL RESULT
        Serial.println("[FIREBASE] Publish : OK");
        Serial.println("[FIREBASE] Urutan : Realtime -> History");
        Serial.println("[FIREBASE] History dan Realtime konsisten");
        return true;
}
//  UPDATE STATUS MASTER
const unsigned long SYSTEM_STATUS_INTERVAL = 7000;
unsigned long lastSystemStatusUpdate = 0;
void updateSystemStatus() {
    FirebaseJson json;
    json.set("status", "ONLINE");
    json.set("wifiRSSI", WiFi.RSSI());
    json.set("ipAddress", WiFi.localIP().toString());
    json.set("lastUpdate/.sv", "timestamp");
    if (Firebase.setJSON(fbdo, "/Realtime/System", json)) {
        esp_task_wdt_reset();
        markFirebaseHealthy("system heartbeat");
        Serial.println("[SYSTEM] Status Master Updated");
    } else {
        Serial.printf("[SYSTEM] GAGAL : %s\n", fbdo.errorReason().c_str());
        requestFirebaseRecovery("System heartbeat gagal");
    }
}
//  PROCESS MASTER SYSTEM STATUS HEARTBEAT
//  Status Master dipublish sebagai maintenance terjadwal, bukan sebagai bagian dari event sensor Node A / Node B.
void processSystemStatus() {
    if (millis() - lastSystemStatusUpdate < SYSTEM_STATUS_INTERVAL) {
        return;
    }
    lastSystemStatusUpdate = millis();
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    beginFirebaseMaintenanceTimeout();
    updateSystemStatus();
    endFirebaseMaintenanceTimeout();
}
//  MASTER DIAGNOSTICS PUBLISHER
//  Tujuan: Menyimpan snapshot diagnostic Master terbaru, Tidak menyimpan history.
//  - Tidak menjadi bagian dari atomic publish sensor, Tidak memodifikasi /Realtime/NodeA atau /Realtime/NodeB.
//  Firebase: /Diagnostics/Master
void updateMasterDiagnostics() {
    //  Diagnostic hanya dipublish ketika Wi-Fi tersedia.
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    FirebaseJson diagnostic;
    //  MASTER STATUS
    diagnostic.set("status", "ONLINE");
    diagnostic.set("lastUpdate/.sv", "timestamp");
    //  WIFI
    diagnostic.set("wifi/connected", WiFi.status() == WL_CONNECTED);
    diagnostic.set("wifi/rssi", WiFi.RSSI());
    diagnostic.set("wifi/channel", WiFi.channel());
    diagnostic.set("wifi/ip", WiFi.localIP().toString());
    diagnostic.set("wifi/recoveryCount", diagnosticWiFiRecoveryCount);
    //  NTP
    diagnostic.set("ntp/synchronized", timeSynchronized);
    diagnostic.set("ntp/recoveryCount", diagnosticNtpRecoveryCount);
    //  FIREBASE
    diagnostic.set("firebase/success", diagnosticFirebaseSuccess);
    diagnostic.set("firebase/failure", diagnosticFirebaseFailure);
    //  Waktu terakhir atomic publish sensor berhasil penuh, History + Realtime sudah sama-sama berhasil.
    diagnostic.set("firebase/lastPublish", diagnosticLastFirebasePublishTimestamp);
    diagnostic.set("firebase/recoveryActive", firebaseRecoveryActive);
    diagnostic.set("firebase/recoveryAttempts", firebaseRecoveryAttemptCount);
    if (firebaseRecoveryActive) {
        diagnostic.set("firebase/recoveryDurationMs", millis() - firebaseRecoveryStartedAt);
    }
    else {
        diagnostic.set("firebase/recoveryDurationMs", 0);
    }
    //  HISTORY
    diagnostic.set("history/success", diagnosticHistorySuccess);
    diagnostic.set("history/failure", diagnosticHistoryFailure);
    //  REALTIME
    diagnostic.set("realtime/success", diagnosticRealtimeSuccess);
    diagnostic.set("realtime/failure", diagnosticRealtimeFailure);
    //  RETRY
    diagnostic.set("retry/success", diagnosticRetrySuccess);
    diagnostic.set("retry/failure", diagnosticRetryFailure);
    //  PENDING QUEUE
    diagnostic.set("queue/pending", pendingQueueCount);
    diagnostic.set("queue/capacity", MAX_PENDING_EVENTS);
    diagnostic.set("queue/utilization", ((float)pendingQueueCount / (float)MAX_PENDING_EVENTS) * 100.0f);
    //  SENSOR INGRESS QUEUE
    diagnostic.set("sensorIngress/pending", getSensorIngressCount());
    diagnostic.set("sensorIngress/capacity", MAX_SENSOR_INGRESS_EVENTS);
    diagnostic.set("sensorIngress/dropped", diagnosticSensorIngressDropCount);
    //  LAST EVENT
    diagnostic.set("lastEvent/counter", diagnosticLastEventCounter);
    diagnostic.set("lastEvent/eventId", diagnosticLastEventId);
    //  LAST FAILURE
    diagnostic.set("lastFailure/reason", diagnosticLastFailureReason);
    //  WRITE FIREBASE
    unsigned long firebaseStart = millis();
    Serial.println("[FIREBASE TIMING] Diagnostics Master START");
    bool firebaseResult = Firebase.setJSON(fbdo, "/Diagnostics/Master", diagnostic);
    esp_task_wdt_reset();
    unsigned long firebaseDuration = millis() - firebaseStart;
    if (firebaseResult) {
        markFirebaseHealthy("master diagnostics");
        Serial.print("[FIREBASE TIMING] Diagnostics Master OK : ");
        Serial.print(firebaseDuration);
        Serial.println(" ms");
        Serial.println("[DIAGNOSTIC] Master updated");
    }
    else {
        Serial.print("[FIREBASE TIMING] Diagnostics Master FAIL : ");
        Serial.print(firebaseDuration);
        Serial.println(" ms");
        Serial.print("[DIAGNOSTIC] Master update gagal : ");
        Serial.println(fbdo.errorReason());
        requestFirebaseRecovery("Diagnostics Master gagal");
    }
}
void processMasterDiagnostics() {
    if (millis() - lastMasterDiagnosticsUpdate < MASTER_DIAGNOSTICS_INTERVAL) {
        return;
    }
    lastMasterDiagnosticsUpdate = millis();
    beginFirebaseMaintenanceTimeout();
    updateMasterDiagnostics();
    endFirebaseMaintenanceTimeout();
}
//  NODE DIAGNOSTICS PUBLISHER
//  Tujuan: Menyimpan snapshot diagnostic Node A dan Node B terbaru, Tidak menyimpan history.
//  - Tidak mengubah /Realtime/NodeA atau /Realtime/NodeB, Status node ditentukan dari waktu terakhir Master menerima data.
//  Firebase: /Diagnostics/NodeA, /Diagnostics/NodeB
//  Status: WAITING -> node belum pernah mengirim data, ONLINE  -> data terakhir masih dalam NODE_DIAGNOSTICS_TIMEOUT
//  OFFLINE -> node pernah mengirim, tetapi sudah melewati timeout.
void updateNodeDiagnostics() {
    //  Diagnostic hanya dipublish ketika Wi-Fi tersedia.
    if (WiFi.status() != WL_CONNECTED) {
        return;
    }
    //  NODE A
    FirebaseJson nodeADiagnostic;
    bool nodeAOnline = false;
    String nodeAStatus = "WAITING";
    unsigned long nodeAAgeMs = 0;
    if (diagnosticNodeAHasData) {
        nodeAAgeMs = millis() - lastNodeAReceiveAt;
        nodeAOnline = nodeAAgeMs <= NODE_DIAGNOSTICS_TIMEOUT;
        nodeAStatus = nodeAOnline ? "ONLINE" : "OFFLINE";
    }
    nodeADiagnostic.set("status", nodeAStatus);
    nodeADiagnostic.set("online", nodeAOnline);
    nodeADiagnostic.set("hasData", diagnosticNodeAHasData);
    nodeADiagnostic.set("nodeId", 1);
    nodeADiagnostic.set("protocol", "HTTP");
    nodeADiagnostic.set("receiveCount", diagnosticNodeAReceiveCount);
    nodeADiagnostic.set("lastReceive", diagnosticNodeALastReceiveTimestamp);
    nodeADiagnostic.set("ageMs", nodeAAgeMs);
    nodeADiagnostic.set("timeoutMs", NODE_DIAGNOSTICS_TIMEOUT);
    nodeADiagnostic.set("lastUpdate/.sv", "timestamp");
    unsigned long firebaseStart = millis();
    Serial.println("[FIREBASE TIMING] Diagnostics Node A START");
    bool firebaseResult = Firebase.setJSON(fbdo, "/Diagnostics/NodeA", nodeADiagnostic);
    esp_task_wdt_reset();
    unsigned long firebaseDuration = millis() - firebaseStart;
    if (firebaseResult) {
        markFirebaseHealthy("node A diagnostics");
        Serial.print("[FIREBASE TIMING] Diagnostics Node A OK : ");
        Serial.print(firebaseDuration);
        Serial.println(" ms");
        Serial.println("[DIAGNOSTIC] Node A updated");
    }
    else {
        Serial.print("[FIREBASE TIMING] Diagnostics Node A FAIL : ");
        Serial.print(firebaseDuration);
        Serial.println(" ms");
        Serial.print("[DIAGNOSTIC] Node A update gagal : ");
        Serial.println(fbdo.errorReason());
    }
    //  NODE B
    FirebaseJson nodeBDiagnostic;
    bool nodeBOnline = false;
    String nodeBStatus = "WAITING";
    unsigned long nodeBAgeMs = 0;
    if (diagnosticNodeBHasData) {
        nodeBAgeMs = millis() - lastNodeBReceiveAt;
        nodeBOnline = nodeBAgeMs <= NODE_DIAGNOSTICS_TIMEOUT;
        nodeBStatus = nodeBOnline ? "ONLINE" : "OFFLINE";
    }
    nodeBDiagnostic.set("status", nodeBStatus);
    nodeBDiagnostic.set("online", nodeBOnline);
    nodeBDiagnostic.set("hasData", diagnosticNodeBHasData);
    nodeBDiagnostic.set("nodeId", 2);
    nodeBDiagnostic.set("protocol", "ESP-NOW");
    nodeBDiagnostic.set("receiveCount", diagnosticNodeBReceiveCount);
    nodeBDiagnostic.set("lastReceive", diagnosticNodeBLastReceiveTimestamp);
    nodeBDiagnostic.set("ageMs", nodeBAgeMs);
    nodeBDiagnostic.set("timeoutMs", NODE_DIAGNOSTICS_TIMEOUT);
    nodeBDiagnostic.set("mac", macNodeB);
    nodeBDiagnostic.set("lastUpdate/.sv", "timestamp");
    unsigned long firebaseNodeBStart = millis();
    Serial.println("[FIREBASE TIMING] Diagnostics Node B START");
    bool firebaseNodeBResult = Firebase.setJSON(fbdo, "/Diagnostics/NodeB", nodeBDiagnostic);
    esp_task_wdt_reset();
    unsigned long firebaseNodeBDuration = millis() - firebaseNodeBStart;
    if (firebaseNodeBResult) {
    markFirebaseHealthy("node B diagnostics");
    Serial.print("[FIREBASE TIMING] Diagnostics Node B OK : ");
    Serial.print(firebaseNodeBDuration);
    Serial.println(" ms");
    Serial.println("[DIAGNOSTIC] Node B updated");
    }
    else {
        Serial.print("[FIREBASE TIMING] Diagnostics Node B FAIL : ");
        Serial.print(firebaseNodeBDuration);
        Serial.println(" ms");
        Serial.print("[DIAGNOSTIC] Node B update gagal : ");
        Serial.println(fbdo.errorReason());
    }
}
unsigned long lastNodeDiagnosticsUpdate = 0;
void processNodeDiagnostics() {
    if (millis() - lastNodeDiagnosticsUpdate < MASTER_DIAGNOSTICS_INTERVAL) {
        return;
    }
    lastNodeDiagnosticsUpdate = millis();
    beginFirebaseMaintenanceTimeout();
    updateNodeDiagnostics();
    endFirebaseMaintenanceTimeout();
}
//  PROSES NODE A: HTTP -> FIREBASE
bool processNodeA() {
    float rataDebu = average(nodeA.debu, NUM_SENSOR_A);
    float rataLux = average(nodeA.cahaya, NUM_SENSOR_A);
    String status = getStatus(rataDebu, rataLux);
    Serial.println();
    Serial.println("==================================================");
    Serial.println("[NODE A] Data diterima melalui HTTP");
    Serial.printf("Ruangan              : LAB. KIK JTE (ID:%d)\n", nodeA.nodeId);
    Serial.println("------------------ Debu ------------------");
    for (
        int i = 0;
        i < NUM_SENSOR_A;
        i++) {
        Serial.printf("S%d : %.2f ug/m3\n", i, nodeA.debu[i]);
    }
    Serial.println("----------------- Cahaya -----------------");
    for (
        int i = 0;
        i < NUM_SENSOR_A;
        i++) {
        Serial.printf("S%d : %.2f Lux\n", i, nodeA.cahaya[i]);
    }
    Serial.printf("Rata-rata Debu   : %.2f ug/m3\n", rataDebu);
    Serial.printf("Rata-rata Cahaya : %.2f Lux\n", rataLux);
    Serial.print("Status            : ");
    Serial.println(status);
    FirebaseJson dataJson;
    dataJson.set("nodeId", nodeA.nodeId);
    dataJson.set("mac", macNodeA);
    dataJson.set("ruangan", "LAB. KIK JTE");
    for (
        int i = 0;
        i < NUM_SENSOR_A;
        i++) {
        dataJson.set("debu/S" + String(i), nodeA.debu[i]);
        dataJson.set("cahaya/S" + String(i), nodeA.cahaya[i]);
    }
    dataJson.set("debu/rata", rataDebu);
    dataJson.set("cahaya/rata", rataLux);
    dataJson.set("keterangan", status);
    String eventId = createEventId(nodeA.nodeId);
    diagnosticLastEventCounter = eventCounter;
    diagnosticLastEventId = eventId;
    uint64_t eventTimestamp = getEventTimestamp();
    Serial.print("[EVENT TIME] Timestamp : ");
    Serial.println(eventTimestamp);
    bool published = publishNodeData("/Realtime/NodeA", "/sensor_logs/NodeA",
        dataJson, eventId, eventTimestamp, NUM_SENSOR_A, "Node A");
    if (!published) {
        if (lastPublishRecoveryStage == PENDING_STAGE_HISTORY_ONLY) {
            Serial.println("[QUEUE] Firebase publish Node A gagal pada tahap History");
        }
        else {
            Serial.println("[QUEUE] Firebase publish Node A gagal pada tahap Realtime");
        }
        bool queued = enqueuePendingEvent(nodeA.nodeId, NUM_SENSOR_A,
            "Node A", macNodeA, "LAB. KIK JTE", eventId, eventTimestamp,
            lastPublishRecoveryStage, dataJson);
        if (queued) {
            Serial.println("[QUEUE] Node A berhasil masuk Pending Queue");
        }
        else {
            Serial.println("[QUEUE] Node A GAGAL masuk Pending Queue");
        }
    }
    Serial.println("==================================================");
    return published;
}
//  PROSES NODE B: ESP-NOW -> FIREBASE
bool processNodeB() {
    float rataDebu = average(nodeB.debu, NUM_SENSOR_B);
    float rataLux = average(nodeB.cahaya, NUM_SENSOR_B);
    String status = getStatus(rataDebu, rataLux);
    Serial.println();
    Serial.println("==================================================");
    Serial.println("[NODE B] Data diterima melalui ESP-NOW");
    Serial.print("MAC Pengirim         : ");
    Serial.println(macNodeB);
    Serial.printf("Ruangan              : Kontainer (ID:%d)\n", nodeB.nodeId);
    Serial.println(
        "------------------ Debu ------------------");
    for (
        int i = 0;
        i < NUM_SENSOR_B;
        i++) {
        Serial.printf("S%d : %.2f ug/m3\n", i, nodeB.debu[i]);
    }
    Serial.println(
        "----------------- Cahaya -----------------");
    for (
        int i = 0;
        i < NUM_SENSOR_B;
        i++) {
        Serial.printf("S%d : %.2f Lux\n", i, nodeB.cahaya[i]);
    }
    Serial.printf("Rata-rata Debu   : %.2f ug/m3\n", rataDebu);
    Serial.printf("Rata-rata Cahaya : %.2f Lux\n", rataLux);
    Serial.print("Status            : ");
    Serial.println(status);
    FirebaseJson dataJson;
    dataJson.set("nodeId", nodeB.nodeId);
    dataJson.set("mac", macNodeB);
    dataJson.set("ruangan", "Kontainer");
    for (
        int i = 0;
        i < NUM_SENSOR_B;
        i++) {
        dataJson.set("debu/S" + String(i), nodeB.debu[i]);
        dataJson.set("cahaya/S" + String(i), nodeB.cahaya[i]);
    }
    dataJson.set("debu/rata", rataDebu);
    dataJson.set("cahaya/rata", rataLux);
    dataJson.set("keterangan", status);
    String eventId = createEventId(nodeB.nodeId);
    diagnosticLastEventCounter = eventCounter;
    diagnosticLastEventId = eventId;
    uint64_t eventTimestamp = getEventTimestamp();
    Serial.print("[EVENT TIME] Timestamp : ");
    Serial.println(eventTimestamp);
    bool published = publishNodeData("/Realtime/NodeB", "/sensor_logs/NodeB",
        dataJson, eventId, eventTimestamp, NUM_SENSOR_B, "Node B");
    if (!published) {
        if (lastPublishRecoveryStage == PENDING_STAGE_HISTORY_ONLY) {
            Serial.println("[QUEUE] Firebase publish Node B gagal pada tahap History");
        }
        else {
            Serial.println("[QUEUE] Firebase publish Node B gagal pada tahap Realtime");
        }
        bool queued = enqueuePendingEvent(nodeB.nodeId,
            NUM_SENSOR_B, "Node B", macNodeB,
            "Kontainer", eventId, eventTimestamp, lastPublishRecoveryStage,
            dataJson);
        if (queued) {
            Serial.println("[QUEUE] Node B berhasil masuk Pending Queue");
        } else {
            Serial.println("[QUEUE] Node B GAGAL masuk Pending Queue");
        }
    }
    Serial.println("==================================================");
    //  Catat akhir pemrosesan Node B agar maintenance tidak langsung berjalan pada iterasi loop yang sama setelah event sensor.
    lastSensorProcessAt = millis();
    return published;
}
//  HTTP HANDLER NODE A
void handleNodeA() {
    Serial.println();
    Serial.println("==================================================");
    Serial.println("[HTTP] Request Node A diterima");
    //  NODE A CLIENT INFORMATION
    Serial.print("[HTTP] Client IP     : ");
    Serial.println(server.client().remoteIP());
    Serial.print("[HTTP] Client Port   : ");
    Serial.println(server.client().remotePort());
    Serial.print("[HTTP] Master IP      : ");
    Serial.println(WiFi.localIP());
    Serial.print("[HTTP] Master RSSI    : ");
    Serial.print(WiFi.RSSI());
    Serial.println(" dBm");
    //  CEK BODY HTTP
    if (!server.hasArg("plain")) {
        Serial.println("[HTTP] ERROR: Body kosong");
        server.send(400, "application/json", "{\"status\":\"error\",\"message\":\"body kosong\"}");
        return;
    }
    String body = server.arg("plain");
    //  PARSING JSON
    FirebaseJson json;
    FirebaseJsonData result;
    json.setJsonData(body);
    SensorIngressEvent event;
    memset(&event, 0, sizeof(event));
    event.nodeId = 1;
    event.sensorCount = NUM_SENSOR_A;
    event.receivedAtMillis = millis();
    strlcpy(event.mac, "HTTP-WIFI", sizeof(event.mac));
    //  NODE ID
    json.get(result, "nodeId");
    if (!result.success) {
        Serial.println("[HTTP] ERROR: nodeId tidak ditemukan");
        server.send(400, "application/json", "{\"status\":\"error\",\"message\":\"nodeId tidak ditemukan\"}");
        return;
    }
    if (result.intValue != 1) {
        Serial.println("[HTTP] ERROR: Node ID bukan Node A");
        server.send(400, "application/json", "{\"status\":\"error\",\"message\":\"nodeId tidak valid\"}");
        return;
    }
    //  PARSING SENSOR DEBU
    for (uint8_t i = 0; i < NUM_SENSOR_A; i++) {
        String path = "debu/[" + String(i) + "]";
        json.get(result, path);
        if (!result.success) {
            Serial.print("[HTTP] ERROR membaca debu S");
            Serial.println(i);
            server.send(400, "application/json", "{\"status\":\"error\",\"message\":\"data debu tidak lengkap\"}");
            return;
        }
        event.debu[i] = result.floatValue;
    }
    //  PARSING SENSOR CAHAYA
    for (uint8_t i = 0; i < NUM_SENSOR_A; i++) {
        String path = "cahaya/[" + String(i) + "]";
        json.get(result, path);
        if (!result.success) {
            Serial.print("[HTTP] ERROR membaca cahaya S");
            Serial.println(i);
            server.send(400, "application/json", "{\"status\":\"error\",\"message\":\"data cahaya tidak lengkap\"}");
            return;
        }
        event.cahaya[i] = result.floatValue;
    }
    markSensorIngressDiagnostics(&event);
    if (!enqueueSensorIngressEvent(&event)) {
        server.send(503, "application/json", "{\"status\":\"error\",\"message\":\"sensor ingress queue penuh\"}");
        Serial.println("[HTTP] Response 503 - Sensor ingress queue penuh");
        return;
    }
    Serial.println("[HTTP] Parsing berhasil");
    Serial.println("[HTTP] Event Node A masuk Sensor Ingress Queue");
    server.send(200, "application/json", "{\"status\":\"ok\",\"message\":\"Node A diterima Master\"}");
    Serial.println("[HTTP] Response 200 OK");
}
//  HTTP 404 HANDLER
void handleNotFound(){
    server.send(404, "application/json", "{\"status\":\"error\",\"message\":\"endpoint tidak ditemukan\"}");
}
//  INISIALISASI mDNS
void initMDNS() {
    Serial.println();
    Serial.println("==========================================");
    Serial.println("[mDNS] Initialization");
    if (!MDNS.begin(MASTER_HOSTNAME)) {
        Serial.println("[mDNS] Gagal memulai mDNS");
        Serial.println("==========================================");
        return;
    }
    //  Daftarkan layanan HTTP
    MDNS.addService("http", "tcp", 80);
    Serial.println("[mDNS] Aktif");
    Serial.print("[mDNS] Hostname : ");
    Serial.print(MASTER_HOSTNAME);
    Serial.println(".local");
    Serial.print("[mDNS] IP       : ");
    Serial.println(WiFi.localIP());
    Serial.println("==========================================");
}
//  NETWORK DIAGNOSTIC - MASTER
void printNetworkInfo() {
    Serial.println();
    Serial.println("==================================================");
    Serial.println("             MASTER NETWORK DIAGNOSTIC");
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
    Serial.print("[mDNS] Hostname       : ");
    Serial.print(MASTER_HOSTNAME);
    Serial.println(".local");
    Serial.print("[HTTP] Port           : ");
    Serial.println(80);
    Serial.print("[HTTP] Endpoint       : http://");
    Serial.print(WiFi.localIP());
    Serial.println("/api/nodeA");
    Serial.println("==================================================");
}
//  FIREBASE AUTHENTICATION DIAGNOSTIC
void printFirebaseAuthStatus() {
    if (auth.token.uid.length() > 0) {
        Serial.println();
        Serial.println("[FIREBASE AUTH] Authentication OK");
        Serial.print("[FIREBASE AUTH] UID : ");
        Serial.println(auth.token.uid.c_str());
        Serial.print("[FIREBASE AUTH] Email : ");
        Serial.println(FIREBASE_MASTER_EMAIL);
    } else {
        Serial.println("[FIREBASE AUTH] Authentication belum siap");
    }
}
//  SETUP
void setup() {
    Serial.begin(115200);
    delay(1000);
    initializeWatchdog();
    initializeEventCounter();
    initializePendingQueue();
    Serial.println();
    Serial.println("==================================================");
    Serial.println("MASTER / GATEWAY - HYBRID WSN");
    Serial.println("Node A : Wi-Fi + HTTP");
    Serial.println("Node B : ESP-NOW");
    Serial.println("==================================================");
    //  WI-FI
    WiFi.mode(WIFI_STA);
    WiFi.setHostname("wsn-master");
    WiFi.begin(ssid, password);
    Serial.printf("Menghubungkan ke Wi-Fi: %s ", ssid);
    unsigned long wifiStartTime = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - wifiStartTime < WIFI_CONNECT_TIMEOUT) {
        esp_task_wdt_reset();
        delay(500);
        Serial.print(".");
    }
    Serial.println();
    //  HASIL KONEKSI WI-FI
    if (WiFi.status() == WL_CONNECTED) {
        Serial.println("[WI-FI] Terhubung!");
        Serial.print("Master IP      : ");
        Serial.println(WiFi.localIP());
        Serial.print("Master Channel : ");
        Serial.println(WiFi.channel());
        Serial.print("Master RSSI    : ");
        Serial.print(WiFi.RSSI());
        Serial.println(" dBm");
        printNetworkInfo();
        initializeEventTime();
    } else {
        Serial.println("[WI-FI] Gagal terhubung saat startup");
        Serial.println("[RECOVERY] Wi-Fi akan dicoba kembali dari loop");
        startWiFiRecovery();
    }
    //  mDNS
    initMDNS();
    //  HTTP SERVER
    server.on("/api/nodeA", HTTP_POST, handleNodeA);
    server.onNotFound(handleNotFound);
    server.begin();
    Serial.println();
    Serial.println("[HTTP] Server aktif");
    Serial.print("[HTTP] Endpoint : http://");
    Serial.print(WiFi.localIP());
    Serial.println("/api/nodeA");
    //  FIREBASE
    config.host = FIREBASE_HOST;
    config.api_key = FIREBASE_API_KEY;
    auth.user.email = FIREBASE_MASTER_EMAIL;
    auth.user.password = FIREBASE_MASTER_PASSWORD;
    config.token_status_callback = tokenStatusCallback;
    beginFirebaseStartupTimeout();
    Firebase.begin(&config, &auth);
    esp_task_wdt_reset();
    Firebase.reconnectWiFi(true);
    fbdo.setBSSLBufferSize(4096, 1024);
    //endFirebaseMaintenanceTimeout();
    Serial.println("[FIREBASE] Authentication initialization requested");
    Serial.print("[FIREBASE] Master account : ");
    Serial.println(FIREBASE_MASTER_EMAIL);
    //  Jangan langsung melakukan Firebase write setelah Firebase.begin()/reconnect, Biarkan scheduler normal menjalankan registry.
    lastMasterRegistryUpdate = millis();
    lastMasterDiagnosticsUpdate = millis();
    lastNodeDiagnosticsUpdate = millis();
    lastSystemStatusUpdate = millis();
    Serial.println("[FIREBASE] Startup maintenance ditunda ke scheduler");
    //  ESP-NOW
    esp_task_wdt_reset();
    if (esp_now_init() != ESP_OK) {
        Serial.println("[ESP-NOW] Gagal mengaktifkan subsistem ESP-NOW");
        return;
    }
    esp_now_register_recv_cb(OnDataRecv);
    Serial.println("[ESP-NOW] Receiver Node B aktif");
    //  SYSTEM READY
    Serial.println();
    Serial.println("[SISTEM] Master siap");
    Serial.println("[SISTEM] Node A -> HTTP");
    Serial.println("[SISTEM] Node B -> ESP-NOW");
    Serial.println("==================================================");
}
//  FIREBASE MAINTENANCE SCHEDULER
//  Maksimal satu operasi maintenance Firebase dijalankan dalam satu iterasi loop, Semua jalur maintenance juga menggunakan batas network/socket/server/SSL tersendiri.
//  Tujuan utama: mencegah Queue/System/Discovery/Diagnostics menumpuk dalam satu loop dan memberi kesempatan jalur sensor kembali diproses di iterasi berikutnya.
void runOneFirebaseMaintenance() {
    static uint8_t maintenanceSlot = 0;
    //  PENDING QUEUE adalah maintenance dengan prioritas paling rendah.
    //  Jika event sensor apa pun sedang menunggu, jangan jalankan maintenance Queue.
    //  Node A dan Node B memiliki prioritas sensor yang sama melalui ingress FIFO.
    if (maintenanceSlot == 4 && sensorIngressHasData()) {
        esp_task_wdt_reset();
        return;
    }
    switch (maintenanceSlot) {
        case 0:
            processSystemStatus();
            break;
        case 1:
            updateMasterRegistry();
            break;
        case 2:
            processMasterDiagnostics();
            break;
        case 3:
            processNodeDiagnostics();
            break;
        case 4:
            processPendingQueue();
            break;
    }
    maintenanceSlot++;
    if (maintenanceSlot >= 5) {
        maintenanceSlot = 0;
    }
}
//  SENSOR INGRESS PROCESSOR
//  Event dari Node A dan Node B diproses dari satu FIFO bersama agar prioritas
//  sensor konsisten dan tidak ada node yang mendapatkan jalur khusus.
void processNextSensorIngressEvent() {
    SensorIngressEvent event;
    if (!dequeueSensorIngressEvent(&event)) {
        return;
    }
    if (event.nodeId == 1) {
        nodeA.nodeId = event.nodeId;
        macNodeA = String(event.mac);
        for (uint8_t i = 0; i < NUM_SENSOR_A; i++) {
            nodeA.debu[i] = event.debu[i];
            nodeA.cahaya[i] = event.cahaya[i];
        }
        adaDataNodeA = true;
        processNodeA();
        adaDataNodeA = false;
        Serial.println("[SENSOR QUEUE] Node A event selesai diproses");
    }
    else if (event.nodeId == 2) {
        nodeB.nodeId = event.nodeId;
        macNodeB = String(event.mac);
        for (uint8_t i = 0; i < NUM_SENSOR_B; i++) {
            nodeB.debu[i] = event.debu[i];
            nodeB.cahaya[i] = event.cahaya[i];
        }
        adaDataNodeB = true;
        processNodeB();
        adaDataNodeB = false;
        Serial.println("[SENSOR QUEUE] Node B event selesai diproses");
    }
    else {
        Serial.print("[SENSOR QUEUE] ERROR : Node ID tidak dikenal : ");
        Serial.println(event.nodeId);
    }
    lastSensorProcessAt = millis();
}
//  LOOP
void loop() {
    //  Firebase Auth/Token Processing
    if (WiFi.status() == WL_CONNECTED) {
        Firebase.ready();
    }
    static unsigned long lastFirebaseAuthDiagnostic = 0;
    if (millis() - lastFirebaseAuthDiagnostic >= 5000) {
        lastFirebaseAuthDiagnostic = millis();
        printFirebaseAuthStatus();
    }
    //  CONNECTION RECOVERY
    handleWiFiRecovery();
    handleNtpRecovery();
    handleFirebaseRecovery();
    //  SENSOR INGRESS
    //  Beri beberapa kesempatan handleClient() untuk menguras request HTTP yang
    //  sudah menunggu sebelum satu event sensor diproses. Ini mengurangi risiko
    //  backlog TCP Node A saat Master baru selesai dari operasi blocking Firebase.
    for (uint8_t i = 0; i < HTTP_DRAIN_MAX_REQUESTS; i++) {
        server.handleClient();
    }
    //  Node A dan Node B menggunakan satu FIFO ingress bersama dan diproses
    //  sebelum semua maintenance Firebase.
    if (sensorIngressHasData()) {
        Serial.print("[SENSOR QUEUE] Pending ingress : ");
        Serial.println(getSensorIngressCount());
    }
    processNextSensorIngressEvent();
    //  Jangan jalankan maintenance segera setelah event sensor selesai atau
    //  ketika masih ada event sensor baru yang menunggu.
    if (sensorIngressHasData() ||
        (millis() - lastSensorProcessAt < SENSOR_PRIORITY_GUARD_MS)) {
        esp_task_wdt_reset();
        return;
    }
    //  FIREBASE MAINTENANCE PATH
    //  Hanya SATU maintenance dijalankan pada satu iterasi loop.
    //  Pending Queue adalah maintenance dengan prioritas paling rendah.
    //  Iterasi berikutnya kembali memprioritaskan sensor ingress.
    runOneFirebaseMaintenance();
    esp_task_wdt_reset();
}