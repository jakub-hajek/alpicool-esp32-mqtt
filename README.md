# Alpicool ESP32 MQTT Gateway

This project transforms an ESP32 into a dedicated BLE-to-MQTT bridge for Alpicool portable fridges. By acting as a gateway, it allows you to monitor and control your cooler through Home Assistant or any MQTT-compatible platform without using the official mobile app.

## Features

* **Real-time Monitoring**: Tracks actual temperature, set temperature, and battery voltage.
* **Full Control**: Remotely toggle power, switch between Eco and Max (Burst) modes, and adjust target temperature.
* **Stability**: Features automatic WiFi reconnection and MQTT-based debug logging.
* **Home Assistant Ready**: Includes pre-configured YAML for climate and sensor entities.

## Prerequisites

* **Hardware**: An ESP32 development board.
* **Software**: [PlatformIO](https://platformio.org) installed (either as a CLI or VS Code extension).
* **Cooler**: An Alpicool-compatible fridge (often identified by BLE names starting with `A1-`, `AK1-`, `AK2-`, or `AK3-`).

---

## Installation & Setup

### 1. Identify your Fridge's BLE Address
The ESP32 requires the specific MAC address of your cooler to connect.
1.  **Disconnect**: Ensure the fridge is **not** currently paired with the Alpicool mobile app.
2.  **Scan**: Run the provided helper script (Note: This will not work on macOS due to BLE address masking):
    ```bash
    python ./python/gatt.py
    ```
3.  **Note the Address**: Look for a device name starting with `A1-`, `AK1-`, etc., and copy its MAC address (e.g., `ff:22:12:07:01:b4`).

### 2. Configuration
Navigate to `src/config/` and create your configuration file from the example:
1.  Rename `config_example.h` to `config.h`.
2.  Edit `config.h` with your specific details:
    * **WiFi**: Enter your `WIFI_SSID` and `WIFI_PASS`.
    * **MQTT**: Enter your `MQTT_SERVER`, `MQTT_USER`, and `MQTT_PASSWORD`.
    * **Fridge**: Paste the MAC address found in Step 2 into `FRIDGE_BLE_ADDRESS`.

### 3. Compile and Upload
Connect your ESP32 to your computer and use PlatformIO to flash the firmware:
```bash
platformio run --target upload --environment esp32dev
```

---

## Home Assistant Integration

### 1. Install an MQTT Broker
Before editing your configuration files, you must have an MQTT broker installed and configured in Home Assistant.
* **Broker Setup**: Most users install the **Mosquitto broker** add-on directly from the Home Assistant Add-on Store.
* **MQTT Integration**: Once the broker is running, go to **Settings > Devices & Services** and ensure the **MQTT Integration** is added and configured to point to your broker.
* **Credentials**: Ensure the username and password used in the MQTT integration match what you have defined in your ESP32 `config.h` file.

### 2. Update configuration.yaml
Add the following to your `configuration.yaml` file to create the climate and sensor entities. This configuration uses the default MQTT topics defined in the project (`tele/alpicool/sensor` and `tele/alpicool/cmd`).

```yaml
mqtt:
  climate:
    - name: "Alpicool Fridge"
      unique_id: "alpicool_fridge_climate"
      initial_hvac_mode: "cool"
      max_temp: 20
      min_temp: -20
      temp_step: 1
      precision: 1
      modes:
        - "off"
        - "cool"
      mode_state_topic: "tele/alpicool/sensor"
      mode_state_template: "{{ 'cool' if value_json.f_on == True else 'off' }}"
      mode_command_topic: "tele/alpicool/cmd"
      mode_command_template: "{ 'fridge_on': {{ 'true' if value == 'cool' else 'false' }} }"
      
      current_temperature_topic: "tele/alpicool/sensor"
      current_temperature_template: "{{ value_json.f_actual_temperature | round(1) }}"
      
      temperature_state_topic: "tele/alpicool/sensor"
      temperature_state_template: "{{ value_json.f_desired_temperature | round(1) }}"
      temperature_command_topic: "tele/alpicool/cmd"
      temperature_command_template: '{"fridge_temperature": {{ value }} }'
      
      preset_modes:
        - "eco"
        - "burst"
      preset_mode_state_topic: "tele/alpicool/sensor"
      preset_mode_value_template: "{{ 'eco' if value_json.f_eco == True else 'burst' }}"
      preset_mode_command_topic: "tele/alpicool/cmd"
      preset_mode_command_template: "{ 'fridge_eco': {{ 'true' if value == 'eco' else 'false' }} }"

  sensor:
    - name: "Fridge Voltage"
      unique_id: "alpicool_fridge_voltage"
      state_topic: "tele/alpicool/sensor"
      unit_of_measurement: "V"
      value_template: "{{ value_json.f_voltage | round(2) }}"
      device_class: "voltage"
```

## Credits
* Based on [alpicoold](https://github.com/johnelliott/alpicoold) by [@johnelliott](https://github.com/johnelliott).
* Protocol reverse engineering by [@klightspeed](https://github.com/klightspeed).
```
