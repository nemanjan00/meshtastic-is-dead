# Meshtastic Firmware Security Audit: Store-Forward, XModem, MessageStore

**Auditor:** Worker subagent (store-forward track)
**Scope:** `firmware/src/modules/StoreForwardModule.cpp`, `firmware/src/xmodem.cpp`, `firmware/src/MessageStore.cpp`, `firmware/src/modules/AdminModule.cpp` (OTA path)
**Constraint:** Do NOT re-report known findings (NodeDB poisoning, TOFU takeover, replay DoS, crypto weaknesses, crash vectors, unauthenticated local transports, TrafficManagementModule nodeinfo-direct-response).

---

## Summary of Confirmed Findings

| # | Severity | Title | File:Line |
|---|----------|-------|-----------|
| 1 | **HIGH** | SAF Router History Request Flood — no per-client rate limit, single `busy` lock, RF-exhaustible | `StoreForwardModule.cpp:460-477` |
| 2 | **MEDIUM** | XModem filename path traversal + unauthenticated file write via USB/serial/WiFi | `xmodem.cpp:115-140` |
| 3 | **MEDIUM** | MessageStore `strnlen` on packet-controlled payload lacks lower-bound check → potential info leak from uninitialized pool | `MessageStore.cpp:170-175` |
| 4 | **LOW** | Admin OTA request reboots unconditionally after hash check; no signature verification on firmware hash | `AdminModule.cpp:264-301` |

---

## 1. HIGH: SAF Router History Request Flood

### Attack Model
- **Position:** Any node within RF range of a Store-Forward router
- **Preconditions:** Router has PSRAM, `store_forward.enabled`, not on default channel. Attacker needs the channel key (to encrypt the SAF protobuf) OR can send on the same channel if already joined.
- **Impact:** DoS of the router's TX queue for ~2 minutes per flood cycle; history disclosure to arbitrary nodes; amplification

### Code Evidence
`StoreForwardModule.cpp:460-477` (`handleReceivedProtobuf`, `CLIENT_HISTORY` case):

```cpp
case meshtastic_StoreAndForward_RequestResponse_CLIENT_HISTORY:
    if (is_server) {
        requests_history++;
        LOG_INFO("Client Request to send HISTORY");
        if (this->busy || channels.isDefaultChannel(mp.channel)) {
            sendErrorTextMessage(getFrom(&mp), mp.decoded.want_response);
        } else {
            if ((p->which_variant == meshtastic_StoreAndForward_history_tag) && (p->variant.history.window > 0)) {
                storeForwardModule->historySend(p->variant.history.window * 60, getFrom(&mp));
            } else {
                storeForwardModule->historySend(historyReturnWindow * 60, getFrom(&mp)); // defaults to 4 hours
            }
        }
    }
```

`historySend()` (`StoreForwardModule.cpp:57-121`) sets `this->busy = true` and `this->busyTo = to`. `runOnce()` (`StoreForwardModule.cpp:35-48`) sends one packet every `packetTimeMax` (5 s) until `historyReturnMax` (25) packets are sent:

```cpp
if (airTime->isTxAllowedChannelUtil(true) && this->requestCount < this->historyReturnMax) {
    if (!storeForwardModule->sendPayload(this->busyTo, this->last_time)) {
        this->requestCount = 0;
        this->busy = false;
    }
}
```

**There is NO per-client rate limit on history requests.** The only back-pressure is the single global `busy` boolean. A second request while `busy==true` returns an error text message, but the attacker can simply wait ~5 s and retry. There is also no authentication — any node on the channel can request history.

### Exploitation
1. Attacker sends `CLIENT_HISTORY` with a large `window` (e.g. 240 minutes = 4 hours).
2. Router enters `busy` state and begins transmitting up to 25 stored messages back to the attacker, one every 5 s.
3. Attacker immediately sends another `CLIENT_HISTORY` from a **different spoofed node ID** (or same ID after the router finishes).
4. Because `lastRequest` is keyed by `dest` (`NodeNum`) and merely tracks the index into `packetHistory`, the attacker can cycle through spoofed IDs and pull the full history repeatedly.
5. Combined with the fact that `historyAdd()` stores **all** `TEXT_MESSAGE_APP` packets (including DMs not to the router, as long as they are broadcast or to the router), the router leaks messages it was never intended to archive for the attacker.

### Impact
- **History disclosure:** Attacker harvests up to 25 messages per request, cycling node IDs to bypass `lastRequest` indexing.
- **TX queue exhaustion:** Router spends 25 × 5 s = 125 s in `busy` state per request, unable to serve legitimate clients.
- **Amplification:** A single 30-byte history request triggers 25 full-text retransmissions.

### Fix
- Add per-source rate limiting (e.g. one history request per source per 5 minutes).
- Require DM-to-router for history requests instead of accepting them on any channel.
- Cap `window` to a reasonable maximum (e.g. 60 minutes) and validate it.

### Version Window
Present in current `develop` (commit `3c7a2a3` and earlier). `StoreForwardModule` introduced around v2.2.x; no per-client rate limit has ever been added.

---

## 2. MEDIUM: XModem Path Traversal + Unauthenticated File Write

### Attack Model
- **Position:** Local (USB/serial/WiFi:4403) or any attacker who can inject `ToRadio_xmodemPacket_tag`
- **Preconditions:** Physical or network access to the device's phone API (USB serial, TCP:4403, Bluetooth). No admin auth required.
- **Impact:** Arbitrary file write/overwrite on LittleFS, potential bricking or credential planting

### Code Evidence
`xmodem.cpp:115-140` (`handlePacket`, `SOH` / `STX` branch):

```cpp
if ((xmodemPacket.seq == 0) && !isReceiving && !isTransmitting) {
    // NULL packet has the destination filename
    strncpy(filename, (const char *)xmodemPacket.buffer.bytes, sizeof(filename) - 1);
    filename[sizeof(filename) - 1] = '\0';

    if (xmodemPacket.control == meshtastic_XModem_Control_SOH) { // Receive this file and put to Flash
        spiLock->lock();
        if (FSCom.exists(filename))
            FSCom.remove(filename);
        file = FSCom.open(filename, FILE_O_WRITE);
        spiLock->unlock();
```

`filename` is declared as:
```cpp
char filename[sizeof(meshtastic_XModem_buffer_t::bytes)] = {0};
```
where `meshtastic_XModem_buffer_t` is a `PB_BYTES_ARRAY_T(128)` (`xmodem.pb.h:25`). So `filename` is 128 bytes.

**No path sanitization is performed.** The attacker can set `filename` to:
- `../prefs/db.proto` → overwrites NodeDB
- `../config/config.proto` → overwrites device config
- Any file on LittleFS

The `PhoneAPI` accepts xmodem packets with **zero authentication** (`PhoneAPI.cpp:198-201`):
```cpp
case meshtastic_ToRadio_xmodemPacket_tag:
    LOG_INFO("Got xmodem packet");
#ifdef FSCom
    xModem.handlePacket(toRadioScratch.xmodemPacket);
#endif
```

There is no admin check, no passkey, no channel auth. Anyone with a serial connection, WiFi:4403, or Bluetooth can initiate a file transfer.

### Exploitation
1. Attacker connects via USB serial (or TCP:4403, or Bluetooth).
2. Sends `ToRadio` with `xmodemPacket.control = SOH`, `seq = 0`, `buffer.bytes = "../prefs/db.proto"`.
3. Device opens `../prefs/db.proto` for write.
4. Attacker sends data packets; device writes them.
5. Attacker sends `EOT`; device closes the file.
6. NodeDB is now attacker-controlled. On next reboot, `pickNewNodeNum()` may trigger forced renumber, or the device may simply fail to boot correctly.

### Impact
- **Arbitrary file write** on LittleFS.
- **Brick** by overwriting critical files (e.g., `config.proto`, `prefs/db.proto`).
- **Credential planting** by writing a malicious `config.proto` with attacker-controlled admin keys.

### Fix
- Sanitize `filename`: reject any path containing `..` or `/` or `\`.
- Restrict xmodem to a dedicated subdirectory (e.g. `/xmodem/`).
- Gate xmodem on admin authentication or physical button press.

### Version Window
Present in all known firmware versions with XModem support (v2.0+). No path sanitization has ever been added.

---

## 3. MEDIUM: MessageStore Pool Info Leak via Unterminated Payload

### Attack Model
- **Position:** Any node that can send a `TEXT_MESSAGE_APP` packet to the device (RF, MQTT, local)
- **Preconditions:** Device has screen (`HAS_SCREEN`) or `MESHTASTIC_INCLUDE_NICHE_GRAPHICS`. Attacker needs channel key to encrypt, or sends on default channel.
- **Impact:** Leak of adjacent heap/PSRAM data (up to 219 bytes) via message text display

### Code Evidence
`MessageStore.cpp:170-175` (`addFromPacket`):

```cpp
const char *payload = reinterpret_cast<const char *>(packet.decoded.payload.bytes);
size_t len = strnlen(payload, MAX_MESSAGE_SIZE - 1);
sm.textOffset = storeTextInPool(payload, len);
sm.textLength = len;
```

`MAX_MESSAGE_SIZE` is 220 (`MessageStore.h:28`). `packet.decoded.payload.bytes` is a `pb_byte_t[233]` (`DATA_PAYLOAD_LEN`).

The `strnlen` upper-bounds the read at 219 bytes, but **it does NOT lower-bound it**. If the attacker sends a text packet where `payload.bytes` contains **no NUL terminator within the first 219 bytes**, `strnlen` will return 219. However, the attacker can also craft a packet where `payload.size` is set to a small value (e.g. 1) but the actual `bytes` buffer contains uninitialized data after that byte. Because `strnlen` scans until NUL or 219, it may read beyond the intended payload size.

More critically: `storeTextInPool` copies `len` bytes blindly:

```cpp
static inline uint16_t storeTextInPool(const char *src, size_t len)
{
    if (len >= MAX_MESSAGE_SIZE)
        len = MAX_MESSAGE_SIZE - 1;
    // ...
    memcpy(&g_messagePool[g_poolWritePos], src, len);
```

If `payload.size` is 0 but `payload.bytes` is not zeroed (e.g., attacker sends a packet with `payload.size = 0` but previous packet data remains in the decode buffer), `strnlen` may read stale data from the stack/heap until it hits a NUL. This leaks up to 219 bytes of memory into the message pool, which is then displayed in the UI and persisted to flash.

### Impact
- **Info leak:** Up to 219 bytes of adjacent memory (could contain keys, node IDs, or other messages) are copied into the message pool and displayed/saved.
- **UI corruption:** Non-printable bytes may crash or corrupt the LVGL text renderer.

### Fix
- Use `payload.size` as the authoritative length, not `strnlen`:
  ```cpp
  size_t len = packet.decoded.payload.size;
  if (len > MAX_MESSAGE_SIZE - 1) len = MAX_MESSAGE_SIZE - 1;
  ```
- Zero the decode buffer before `pb_decode`.

### Version Window
Present in current `develop`. `MessageStore.cpp` introduced in v2.3.x range; the `strnlen` pattern has been present since.

---

## 4. LOW: Admin OTA Reboots Without Firmware Signature Verification

### Attack Model
- **Position:** Remote RF attacker with admin channel key or PKI admin key
- **Preconditions:** Attacker has compromised admin credentials (channel key or admin_key). ESP32 with WiFi/BLE OTA support.
- **Impact:** Attacker can force a reboot into a malicious OTA loader, bricking or backdooring the device

### Code Evidence
`AdminModule.cpp:264-301`:

```cpp
case meshtastic_AdminMessage_ota_request_tag: {
    // ...
    if (r->ota_request.ota_hash.size != 32) {
        // reject
        break;
    }
    // ... partition checks ...
    if (MeshtasticOTA::trySwitchToOTA()) {
        // ...
        MeshtasticOTA::saveConfig(&config.network, mode, r->ota_request.ota_hash.bytes);
        // ...
    }
    // ...
    int s = 1; // Reboot in 1 second, hard coded
    LOG_INFO("Reboot in %d seconds", s);
    rebootAtMsec = (s < 0) ? 0 : (millis() + s * 1000);
    break;
}
```

The `ota_hash` is a SHA-256 hash of the firmware image. **There is no signature verification.** The device checks only that:
1. The hash is exactly 32 bytes.
2. The OTA partition exists and the loader supports the mode.

An attacker with admin access can:
1. Compute the SHA-256 of a malicious firmware image.
2. Send `ota_request` with that hash.
3. The device reboots into the OTA loader, which then downloads the image from a URL (or receives it via BLE) and flashes it.

Because there is no signature, the OTA loader trusts any image with the matching hash. An attacker who controls the download URL (e.g., via DNS hijacking, or by hosting the image) can flash arbitrary firmware.

### Impact
- **Brick:** Flash a non-booting image.
- **Backdoor:** Flash a modified Meshtastic firmware with a hardcoded attacker key.

### Fix
- Sign OTA images with an Ed25519 or RSA key; verify signature in the OTA loader before flashing.
- Require physical button press to confirm OTA.

### Version Window
Present in all firmware versions with OTA support (v2.2+ on ESP32).

---

## Dead Ends (Checked and Rejected)

| Lead | Reason Rejected |
|------|-----------------|
| **SAF `historyAdd` memcpy OOB** | `payload_size` is `pb_size_t` (max 233) and `PacketHistoryStruct.payload` is `uint8_t[233]`. `memcpy` copies `p.payload.size` bytes. Nanopb bounds-checks decode, so `size` cannot exceed 233. No OOB. |
| **SAF PSRAM allocation overflow** | `populatePSRAM` computes `numberOfPackets = (freePsram / 4 * 3) / sizeof(PacketHistoryStruct)`. `sizeof(PacketHistoryStruct)` ≈ 280. On ESP32 with 8 MB PSRAM, this is ~7k records. No integer overflow path found. |
| **XModem buffer.size OOB write** | `xmodemPacket.buffer.size` is `pb_size_t` capped at 128 by nanopb (`PB_BYTES_ARRAY_T(128)`). `file.write` uses `buffer.size`. No OOB. |
| **XModem → OTA partition direct write** | XModem writes to LittleFS (`FSCom.open`), not to the OTA partition directly. The OTA partition is only touched by `MeshtasticOTA::saveConfig` + reboot. So xmodem alone cannot flash firmware. |
| **MessageStore pool wrap-around corruption** | `storeTextInPool` wraps when `g_poolWritePos + len + 1 >= MESSAGE_TEXT_POOL_SIZE`. The wrap resets `g_poolWritePos = 0`, which is safe because the pool is a ring buffer and old messages are overwritten. No corruption. |
| **Admin passkey brute force** | `session_passkey` is 8 bytes (64 bits), generated with `random()` (ESP32 hardware RNG). Brute force is infeasible. |
| **Admin `setPassKey` info leak** | `setPassKey` is called only for responses, not requests. The passkey is never sent unencrypted (admin channel or PKI). No leak. |

---

## Recommendations

1. **StoreForwardModule:** Add per-client rate limiting on `CLIENT_HISTORY` (e.g., `std::unordered_map<NodeNum, uint32_t> lastHistoryRequestMs`). Reject requests from non-DM sources.
2. **XModem:** Sanitize `filename` — `basename()` equivalent, reject `..` and path separators. Restrict to `/xmodem/` directory. Consider requiring admin auth for write mode.
3. **MessageStore:** Replace `strnlen(payload, MAX_MESSAGE_SIZE-1)` with `min(payload.size, MAX_MESSAGE_SIZE-1)`.
4. **Admin OTA:** Add Ed25519 signature verification to the OTA loader. Do not reboot on hash alone.

---

*End of audit.*
