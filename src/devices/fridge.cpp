#include "fridge.h"
#include "Arduino.h"
#include "NimBLEDevice.h"
#include "model/DataModel.h"

// Tag must match platformio.ini -D TAG="\"ALPICOOL\"" for visibility
static const char * MODULE = "ALPICOOL"; 
struct StatusReport last_status_report;

static const uint8_t cmd_bind[] = {0xfe, 0xfe, 0x03, 0x00, 0x01, 0xff};
static const uint8_t cmd_ping[] = {0xfe, 0xfe, 0x03, 0x01, 0x02, 0x00};

static const uint16_t POLLING_INTERVAL = 3500;   // ~3.4s as seen in phone app capture
static const uint16_t AUTH_TIMEOUT     = 15000;   // fridge takes ~8-10s to auth after first write
static volatile bool ack_received = false;

/**
 * Handle incoming data notifications from the fridge
 */
static void notifyCallback(BLERemoteCharacteristic *remoteCharacteristic, uint8_t *data, size_t length, bool isNotify)
{
    ack_received = true;

    char hex[97];
    int dump_len = (length > 32) ? 32 : length;
    for (int i = 0; i < dump_len; i++) sprintf(hex + i * 3, "%02x ", data[i]);
    hex[dump_len * 3] = '\0';
    Serial.printf("[FRIDGE] Notify %d bytes: %s\n", length, hex);

    if (length >= 18) {
        struct StatusReport * r = (struct StatusReport *) data;
        last_status_report = *r;

        Serial.printf("[FRIDGE] Parsed >> Temp:%d Set:%d V:%d.%dV On:%d Eco:%d\n",
              r->Sensors.Temp, r->Settings.TempSet,
              r->Sensors.InputV1, r->Sensors.InputV2,
              r->Settings.On, r->Settings.EcoMode);

        DataModel::getInstance().fridge_data.actual_temperature = 1.0f * r->Sensors.Temp;
        DataModel::getInstance().fridge_data.desired_temperature = 1.0f * r->Settings.TempSet;
        DataModel::getInstance().fridge_data.voltage = 1.0f * r->Sensors.InputV1 + 0.1f * r->Sensors.InputV2;
        DataModel::getInstance().fridge_data.eco = r->Settings.EcoMode;
        DataModel::getInstance().fridge_data.on = r->Settings.On;
        DataModel::getInstance().fridge_data.data_valid = true;
    } else {
        Serial.printf("[FRIDGE] Short notification (%d bytes)\n", length);
    }
}

class FridgeClientCallbacks : public BLEClientCallbacks
{
private:
    Fridge * fridge;
public:
    FridgeClientCallbacks(Fridge *p) : BLEClientCallbacks() { fridge = p; }

    void onConnect(BLEClient *client) {
        log_i("Bluetooth Connected");
        client->updateConnParams(120, 120, 0, 600);
    }

    void onDisconnect(BLEClient *client) {
        log_i("Bluetooth Disconnected");
        fridge->ondisconnect();
    }
};

Fridge::Fridge(BLEUUID pserviceUUID, BLEUUID pwriteCharUUID, BLEUUID preadCharUUID)
{
    doConnect = false;
    connected = false;
    active = true;
    state = STATE_SEND_INIT;
    server = nullptr;
    serviceUUID = pserviceUUID;
    writeCharUUID = pwriteCharUUID;
    readCharUUID = preadCharUUID;
    
    last_status_report.Header = 0; 

    client = BLEDevice::createClient();
    client->setClientCallbacks(new FridgeClientCallbacks(this));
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
    state = STATE_SEND_INIT;
    ack_received = false;
    last_status_report.Header = 0; 
    DataModel::getInstance().fridge_data.voltage = 0;
    DataModel::getInstance().fridge_data.data_valid = false;
}

// Control methods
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
    log_i("Connecting to %s", server->getAddress().toString().c_str());
    if (!client->connect(server)) return;

    remoteReadCharacteristic = client->getService(serviceUUID)->getCharacteristic(readCharUUID);   
    remoteWriteCharacteristic = client->getService(serviceUUID)->getCharacteristic(writeCharUUID); 

    if (remoteReadCharacteristic) {
        remoteReadCharacteristic->subscribe(true, notifyCallback);
        delay(200);
    }

    connected = true;
    state = STATE_SEND_INIT;
    ack_received = false;
    lastMessageMillis = millis();
}

void Fridge::loop() {
    lastLoop = millis();
    if (doConnect) { connectToServer(); doConnect = false; }
    if (!connected) return;

    switch (state) {
    case STATE_SEND_INIT:
        log_i("Sending bind command (fefe protocol)");
        remoteWriteCharacteristic->writeValue(cmd_bind, 6, true);
        lastMessageMillis = millis();
        state = STATE_WAIT_AUTH;
        break;

    case STATE_WAIT_AUTH:
        if (ack_received) {
            log_i("Fridge responded, starting status polling");
            remoteWriteCharacteristic->writeValue(cmd_ping, 6, true);
            lastMessageMillis = millis();
            state = STATE_POLLING;
        } else if (millis() - lastMessageMillis > AUTH_TIMEOUT) {
            log_i("No response, retrying bind");
            ack_received = false;
            state = STATE_SEND_INIT;
        }
        break;

    case STATE_POLLING:
        if (millis() - lastMessageMillis > POLLING_INTERVAL) {
            remoteWriteCharacteristic->writeValue(cmd_ping, 6, true);
            lastMessageMillis = millis();
        }
        break;
    }
}
