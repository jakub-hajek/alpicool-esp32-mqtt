#include "fridge.h"
#include "Arduino.h"
#include "NimBLEDevice.h"
#include "model/DataModel.h"

static const char * MODULE = "FRIDGE";
struct StatusReport last_status_report;

// Standard Alpicool Command Header: 0xFE 0xEF
// Status Query Command (Ping): 03 + 01 + 02 = Checksum 06
static const uint8_t pingMessage[] = {0xfe, 0xfe, 0x03, 0x01, 0x02, 0x06};

// Login/Handshake Command: 03 + 01 + 01 = Checksum 05
static const uint8_t loginMessage[] = {0xfe, 0xfe, 0x03, 0x01, 0x01, 0x05};

static const uint16_t DELAY_BETWEEN_MESSAGES = 2000;

/**
 * Handle incoming data notifications from the fridge
 */
static void notifyCallback(BLERemoteCharacteristic *remoteCharacteristic, uint8_t *data, size_t length, bool isNotify)
{
    // Always print raw bytes for debugging
    Serial.print("[BLE DATA] Raw: ");
    for (int i = 0; i < length; i++) {
        Serial.printf("%02X ", data[i]);
    }
    Serial.println();

    if (length >= sizeof(struct StatusReport)) {
        struct StatusReport * r = (struct StatusReport *) data;
        last_status_report = *r;

        // Log the parsed values
        Serial.printf("Temp: %i | Set: %i | Volts: %i.%iV\n",
                      r->Sensors.Temp, r->Settings.TempSet, r->Sensors.InputV1, r->Sensors.InputV2);

        // Update the central DataModel
        DataModel::getInstance().fridge_data.actual_temperature = 1.0f * r->Sensors.Temp;
        DataModel::getInstance().fridge_data.desired_temperature = 1.0f * r->Settings.TempSet;
        DataModel::getInstance().fridge_data.voltage = 1.0f * r->Sensors.InputV1 + 0.1f * r->Sensors.InputV2;
        DataModel::getInstance().fridge_data.eco = r->Settings.EcoMode;
        DataModel::getInstance().fridge_data.on = r->Settings.On;
    } else {
        Serial.printf("[WARN] Packet too short: %d bytes (Needs %d)\n", length, sizeof(struct StatusReport));
    }
}

class FridgeClientCallbacks : public BLEClientCallbacks
{
private:
    Fridge * fridge;
public:
    FridgeClientCallbacks(Fridge *p) : BLEClientCallbacks() { fridge = p; }

    void onConnect(BLEClient *client) {
        ESP_LOGI(MODULE, "Bluetooth Connected");
        client->updateConnParams(120, 120, 0, 600);
    }

    void onDisconnect(BLEClient *client) {
        ESP_LOGI(MODULE, "Bluetooth Disconnected");
        fridge->ondisconnect();
    }
};

Fridge::Fridge(BLEUUID pserviceUUID, BLEUUID pwriteCharUUID, BLEUUID preadCharUUID)
{
    esp_log_level_set(MODULE, ESP_LOG_VERBOSE);
    doConnect = false;
    connected = false;
    active = true;
    server = nullptr;
    serviceUUID = pserviceUUID;
    writeCharUUID = pwriteCharUUID;
    readCharUUID = preadCharUUID;
    
    // Initialize Header to 0 to trigger Login loop
    last_status_report.Header = 0; 

    client = BLEDevice::createClient();
    client->setClientCallbacks(new FridgeClientCallbacks(this));
    client->setConnectionParams(32, 160, 0, 900);
    lastLoop = 0;
    lastMessageMillis = 0;
}

void Fridge::setConnected(bool c) { connected = c; }
void Fridge::setDoConnect(bool ds) { doConnect = ds; }
bool Fridge::isConnected() { return connected; }
bool Fridge::getActive() { return active; }
void Fridge::setServer(BLEAdvertisedDevice *s) { server = s; }
bool Fridge::getDoConenct() { return doConnect; }

void Fridge::disconnect() {
    active = false;
    if (connected) client->disconnect();
}

void Fridge::connect() { active = true; }

void Fridge::ondisconnect() {
    connected = false;
    last_status_report.Header = 0; // Reset auth state
    DataModel::getInstance().fridge_data.voltage = 0;
}

/**
 * Control methods: Only work once authorized (Header != 0)
 */
void Fridge::setEcoMode(bool i) {
    if (!connected || last_status_report.Header == 0) return;
    struct Settings s = last_status_report.Settings;
    s.EcoMode = i;
    SetStateCommand cmd;
    std::vector<uint8_t> com = cmd.NewSetStateCommand(s);
    remoteWriteCharacteristic->writeValue(com.data(), com.size(), true);
}

void Fridge::setOnOff(bool i) {
    if (!connected || last_status_report.Header == 0) return;
    struct Settings s = last_status_report.Settings;
    s.On = i;
    SetStateCommand cmd;
    std::vector<uint8_t> com = cmd.NewSetStateCommand(s);
    remoteWriteCharacteristic->writeValue(com.data(), com.size(), true);
}

void Fridge::setTemperature(int8_t i) {
    if (!connected || last_status_report.Header == 0) return;
    int8_t temp = constrain(i, -20, 20);
    SetTempCommand cmd;
    std::vector<uint8_t> com = cmd.NewSetTempCommand(temp);
    remoteWriteCharacteristic->writeValue(com.data(), com.size(), true);
}

void Fridge::connectToServer() {
    ESP_LOGI(MODULE, "Connecting to %s", server->getAddress().toString().c_str());
    
    if (!client->connect(server)) {
        ESP_LOGE(MODULE, "Failed to connect to device");
        return;
    }

    NimBLERemoteService *remoteService = client->getService(serviceUUID);
    if (remoteService == nullptr) {
        client->disconnect();
        return;
    }

    remoteReadCharacteristic = remoteService->getCharacteristic(readCharUUID);
    remoteWriteCharacteristic = remoteService->getCharacteristic(writeCharUUID);

    // Force subscription to bypass property discovery issues
    if (remoteReadCharacteristic) {
        if (remoteReadCharacteristic->subscribe(true, notifyCallback)) {
            ESP_LOGI(MODULE, "Successfully subscribed to fridge notifications");
        }
    }

    // Initial Login attempt to trigger the AP prompt
    if (remoteWriteCharacteristic) {
        remoteWriteCharacteristic->writeValue(loginMessage, 6, true);
        ESP_LOGI(MODULE, "Login sent - Check fridge for 'AP' message!");
    }

    connected = true;
    lastMessageMillis = millis(); 
}

/**
 * Main state machine loop
 */
void Fridge::loop()
{
    lastLoop = millis();
    if (doConnect) {
        connectToServer();
        doConnect = false;
    }

    if (connected && (millis() - lastMessageMillis > DELAY_BETWEEN_MESSAGES)) {
        lastMessageMillis = millis();

        // If Header is still 0, the fridge hasn't authorized us yet
        if (last_status_report.Header == 0) {
            ESP_LOGI(MODULE, "Waiting for Auth... Sending LOGIN. PRESS GEAR BUTTON!");
            remoteWriteCharacteristic->writeValue(loginMessage, 6, true);
        } else {
            // Authorized: Send regular status query
            if (!remoteWriteCharacteristic->writeValue(pingMessage, 6, true)) {
                ESP_LOGE(MODULE, "Communication lost. Reconnecting...");
                disconnect();
                connect();
            }
        }
    }
}
