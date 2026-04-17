# ESP32 MQTT Relay (ESP-IDF, C)

This is a pure C ESP-IDF port of the original Arduino-style ESP32 relay/MQTT sketch.

## Features
- Multiple Wi-Fi credentials with failover cycling
- MQTT publish/subscribe using ESP-IDF `esp-mqtt`
- Relay control on GPIO 5
- Wi-Fi LED on GPIO 2
- `OFF10` command support
- Git-ready project structure

## Topics
- Control: `AppInfoIND/door/control`
- Logs: `AppInfoIND/door/logs`
- Status: `AppInfoIND/door/status`

## Build
```bash
idf.py set-target esp32
idf.py build
```

## Flash
```bash
idf.py -p /dev/ttyUSB0 flash monitor
```

## Push to GitHub
```bash
git init
git add .
git commit -m "Initial ESP-IDF C port"
git branch -M main
git remote add origin <your-remote>
git push -u origin main
```

## Notes
The original sketch used Arduino C++ libraries (`WiFiMulti`, `PubSubClient`).
This port replaces them with:
- manual Wi-Fi credential cycling
- ESP-IDF MQTT client
