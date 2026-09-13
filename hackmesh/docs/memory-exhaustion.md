# Memory exhaustion and nonce reuse — StoreForward and crypto edge cases

This document catalogs memory-related vulnerabilities and crypto nonce edge cases
found in the Meshtastic firmware. All verified by code read (2026-08).

## StoreForward history exhaustion

**Module:** `modules/StoreForwardModule.cpp`

**Data structures:**
- `packetHistory[numberOfPackets]` — ring buffer of `PacketHistoryStruct`
- `numberOfPackets` = compile-time constant (typically 100-500 depending on board)
- Each entry stores: timestamp, from, to, channel, id, payload (up to 256 bytes)

### Vulnerability 1: History flood → memory pressure

**Mechanism:** `historyAdd()` is called for every TEXT_MESSAGE received (line 183-211).
The ring buffer wraps when full, but the **allocation is static** (line 83-85):

```cpp
this->packetHistory.reset(static_cast<PacketHistoryStruct *>(ps_calloc(numberOfPackets, sizeof(PacketHistoryStruct))));
```

**Attack:**
- Send continuous TEXT_MESSAGE packets to a StoreForward server
- Each packet calls `historyAdd()` → fills the ring buffer
- When `packetHistoryTotalCount == records`, wraps to 0 (line 187-189)
- **Effect:** Old history lost, but more importantly:
  - `historySend()` iterates the entire buffer (line 135-140)
  - Under flood, the server spends cycles iterating instead of serving real requests
  - Combined with `busy` flag (line 109), can deny history service to legitimate clients

**Mitigation:** Rate-limit `historyAdd()` calls or bound by sender (`from`).

### Vulnerability 2: HistorySend amplification

**Mechanism:** `historySend(secAgo, to)` sends all matching packets from the history
buffer to a requesting client (line 100-181).

**Attack:**
- Flood the server with packets first (fill history)
- Request history with large `window` (e.g., 24 hours = 1440 minutes)
- Server sends **all stored packets** to the requester
- **Effect:** Amplification factor = `numberOfPackets / request_size`.
  If history holds 500 packets of 200 bytes each = 100KB sent for a ~50 byte request.
  On slow LoRa, this is significant airtime consumption.

**Mitigation:** Cap history response size or rate-limit per client.

### Vulnerability 3: Busy flag starvation

**Mechanism:** `busy` flag is set during `historySend()` (line 109) and cleared
when done. While busy, new history requests are rejected with error (line 40-42).

**Attack:**
- Trigger `historySend()` with maximum window
- While server is `busy`, legitimate clients get `ROUTER_BUSY` responses
- **Effect:** Denial of history service for the duration of the send
  (can be minutes on slow links with full history)

**Mitigation:** Queue history requests or allow parallel sends.

## Crypto nonce construction edge cases

**Module:** `mesh/CryptoEngine.cpp`

### AES-CTR nonce (channel messages)

**Construction:** `initNonce()` (line 290-298):
```cpp
memset(nonce, 0, sizeof(nonce));
// nonce[0..7] = packetId (uint64_t)
memcpy(nonce, &packetId, sizeof(uint64_t));
// nonce[8..11] = fromNode (uint32_t)
memcpy(nonce + sizeof(uint64_t), &fromNode, sizeof(uint32_t));
// nonce[12..15] = zeros (no extra nonce for channel messages)
```

**Nonce = packetId(64) ‖ fromNode(32) ‖ 0(32)**

**Vulnerability: Keystream reuse on (from, id) collision**

- AES-CTR with identical nonce → identical keystream
- XOR two ciphertexts → recover P1 ⊕ P2 (known-plaintext attack if one message is guessed)
- **Condition:** Same `from` + same `id` under the same channel key
- `packetId` is 32-bit (despite being stored as uint64_t, only lower 32 bits vary)
- Wrap-around after 2^32 packets from one node (~4.3 billion, or ~114 years at 1 packet/sec)
- **Practical attack:** Replay an old packet id before it wraps (the dedup window is ~100-300 packets, but a captured packet from hours/days ago might reuse an id if the sender rebooted and reset their id counter)

**Mitigation:** Use 64-bit packet ids, or add a boot counter/epoch to the nonce.

### AES-CCM nonce (PKI DMs)

**Construction:** `encryptCurve25519()` (line 113-153):
```cpp
uint32_t extraNonceTmp = random();  // 32-bit random extra nonce
uint8_t nonce[13];
memset(nonce, 0, sizeof(nonce));
memcpy(nonce, &packetNum, sizeof(uint64_t));  // 8 bytes
memcpy(nonce + sizeof(uint64_t), &fromNode, sizeof(uint32_t));  // 4 bytes, overwrites!
memcpy(nonce + sizeof(uint32_t), &extraNonceTmp, sizeof(uint32_t));  // 3 bytes overlap
```

**Wait, there's a bug here:**
- `nonce` is 13 bytes
- `packetNum` (8 bytes) → nonce[0..7]
- `fromNode` (4 bytes) → nonce[4..7] **overwrites** packetNum high bytes!
- `extraNonceTmp` (4 bytes) → nonce[9..12] but only 3 bytes fit (nonce[9..11])

**Actual nonce layout:**
```
nonce[0..3]   = packetNum low 32 bits
nonce[4..7]   = fromNode (overwrote packetNum high 32 bits!)
nonce[8]      = unused/zero
nonce[9..12]  = extraNonceTmp (but nonce is only 13 bytes, so this is nonce[9..12])
```

Wait, let me re-read the code more carefully...

```cpp
memcpy(nonce, &packetNum, sizeof(uint64_t));           // nonce[0..7] = packetNum
memcpy(nonce + sizeof(uint64_t), &fromNode, sizeof(uint32_t));  // nonce[8..11] = fromNode
memcpy(nonce + sizeof(uint32_t), &extraNonceTmp, sizeof(uint32_t));  // nonce[4..7] = extraNonceTmp OVERWRITES!
```

**Actual nonce layout (corrected):**
```
nonce[0..3]   = packetNum low 32 bits
nonce[4..7]   = extraNonceTmp (overwrote packetNum high 32 bits)
nonce[8..11]  = fromNode
nonce[12]     = unused/zero (13th byte)
```

**Vulnerability: Reduced nonce entropy**

- `packetNum` high 32 bits are **always overwritten** by `extraNonceTmp`
- Effective nonce = `packetNum[0..3] ‖ extraNonceTmp ‖ fromNode`
- `extraNonceTmp` is random, so this is probably fine in practice
- **But:** `packetNum` is supposed to be unique per sender; overwriting half of it
  means two packets with different full `packetNum` but same low 32 bits + same random
  value collide. Probability: 2^-32 for the random part matching.

**Secondary issue: `random()` quality**

- ESP32 `random()` uses hardware RNG, which is good
- But on first boot before entropy accumulates, might be weak
- **Effect:** Predictable `extraNonceTmp` → nonce prediction → PKI nonce reuse

**Mitigation:** Fix the memcpy offsets, or use a proper nonce construction:
```cpp
nonce[0..7]   = packetNum
nonce[8..11]  = fromNode  
nonce[12]     = counter or random byte
```

## MessageStore text pool wraparound

**Module:** `MessageStore.cpp`

**Data structures:**
- `g_messagePool[MESSAGE_TEXT_POOL_SIZE]` — static text pool (typically 64KB)
- `g_poolWritePos` — current write position
- Ring buffer: wraps to 0 when full (line 46-48)

**Vulnerability: Text corruption on wrap**

```cpp
if (g_poolWritePos + len + 1 >= MESSAGE_TEXT_POOL_SIZE) {
    g_poolWritePos = 0;  // Wrap to start
}
memcpy(&g_messagePool[g_poolWritePos], src, len);
g_messagePool[g_poolWritePos + len] = '\0';
```

**Issue:**
- Old messages at the start of the pool are **overwritten without null-termination cleanup**
- A `StoredMessage` with `textOffset` pointing to the old location now reads into
  the new message's text
- **Effect:** Corrupted message text (concatenation of old + new, or truncated)
- **Trigger:** Fill the pool, then add new messages. Old messages' offsets become stale.

**Mitigation:** Track which offsets are valid, or use a proper circular buffer with
generation counters.

## PacketCache malloc exhaustion

**Module:** `mesh/PacketCache.cpp`

**Mechanism:** `cache()` allocates each entry with `malloc()` (line 16-22):
```cpp
PacketCacheEntry *e = (PacketCacheEntry *)malloc(sizeof(PacketCacheEntry) + payload_size + ...);
```

**Vulnerability:** No bound on total cache size; `size` counter tracks bytes but
doesn't enforce a limit. Under sustained traffic, the cache grows until heap
exhaustion.

**Effect:** `malloc()` returns NULL → `LOG_ERROR` but no fallback → packet dropped
or crash if NULL dereferenced downstream.

**Mitigation:** Enforce a max cache size, evict oldest entries when full.

## Version notes

- StoreForward vulnerabilities apply to all versions with the module enabled
- Nonce construction bug in PKI encryption is present in v2.7.x+
- MessageStore wraparound is a design issue in all versions
- PacketCache exhaustion is theoretical but possible under heavy load

## Implementation pointers

- **StoreForward flood:** Use Node Blast or Impersonate to send continuous TEXT_MESSAGE packets
- **Nonce reuse:** Capture packets, wait for id wrap (or reboot sender), replay with same id
- **MessageStore corruption:** Fill message history (50+ messages), add more, read old offsets
- **PacketCache exhaustion:** Sustained high-rate traffic (1+ packet/sec for hours)
