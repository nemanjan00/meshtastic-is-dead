# MQTT Bridge Security Audit — Skeleton (to be filled)

## Scope
Meshtastic firmware MQTT bridge (`src/mqtt/`).

## Files to read
1. `src/mqtt/MQTT.cpp`
2. `src/mqtt/MQTT.h`
3. `src/mqtt/ServiceEnvelope.cpp`
4. `src/mqtt/ServiceEnvelope.h`

## Questions
- (a) Validation on incoming broker publish before injection as RX
- (b) Arbitrary MQTT client → mesh topic → RF rebroadcast
- (c) RF→MQTT→RF loop protection
- (d) JSON/protobuf plaintext leaks + trusted fields from JSON
- (e) ServiceEnvelope decode bounds
- (f) mqttClientProxyMessage path

## Findings
TBD

## Dead ends
TBD
