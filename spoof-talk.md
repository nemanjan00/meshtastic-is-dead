# NodeInfo Spoofing in Meshtastic

Talk notes — based on a live attack observed on Mesh Srbija, May 2026.
Source references are to commits in the `meshtastic/firmware` tree.

---

## 1. The claim

> On Meshtastic, the human identity of a node — name, MAC, hardware model,
> even its public key — is **attacker-controlled** in a single unauthenticated
> broadcast packet.

The only field a receiver doesn't trust is the literal `user.id` string, and
even that protection only landed in May 2025.

---

## 2. How identity is structured

Two layers, and they don't validate each other:

- **Radio layer**: `MeshPacket.from` — a 32-bit node number. Authoritative for
  routing. Not signed. **Attacker-chosen**: a Meshtastic device's own
  `myNodeInfo.my_node_num` is just a config value; flash it, and from that
  moment every packet the device transmits carries that `from`.
- **Application layer**: `User` protobuf inside a `NODEINFO_APP` payload —
  `long_name`, `short_name`, `macaddr`, `hw_model`, `public_key`, `id`.
  Everything humans and UIs see.

Receivers store the User payload in `NodeDB`, keyed by `from`. Nothing in the
User payload is cross-checked against `from`.

Important: `from` and `User.id` are **always internally consistent on
post-v2.6.10 firmware** — the receiver coerces `User.id = "!" + hex(from)`.
The attacker doesn't need to lie about `id`; they pick the `from` and the
`id` follows for free. The only User field that has to carry "borrowed"
content for impersonation to land in clients is `macaddr`, and nothing
cross-checks it.

One more thing observed in Mesh Srbija recordings: the attacker's device
**sends with the spoofed `from`, but only accepts packets addressed to its
original node_num.** Stock firmware ties both directions to
`myNodeInfo.my_node_num` (see `isToUs`), so this asymmetry is not
achievable by re-flashing a config — it requires **custom firmware** that
decouples the TX `from`-stamp from the RX address filter. That's the
threat model: not "someone changed a setting," but "someone is running a
patched build purpose-built for impersonation."

---

## 3. The evidence — packet #3684891

Captured on Jugomesh, gateway `Knez Mihailova`, channel `Srbija`,
2026-05-24 09:36 local.

```
from:        27491528   (0x01A37CC8)
to:          0xFFFFFFFF (broadcast)
portnum:     NODEINFO_APP

User payload:
  id:         !01a37cc8
  long_name:  Labudje Brdo 🦢🦢🦢
  short_name: Mito
  macaddr:    48:CA:43:59:DA:14    (b64 "SMpDWdoU")
  hw_model:   HELTEC_WIRELESS_PAPER
  public_key: IfcU3oKwVnXk/k1p1LOaPeK0c41RPBs0zufoXsLqRlE=
```

Look at the bottom four bytes of the MAC: **`43 59 DA 14`** = `0x4359DA14`.

Legacy Meshtastic invariant: `node_num == last4(macaddr)`. The real
*Labudje Brdo / Mito* lives at `node_num = 0x4359DA14`. The sender's `from`
is `0x01A37CC8`. **This is not "attacker keeps their own `from` and lies in
the payload."** Recorded packet logs from Mesh Srbija show every packet
from this attacker — NodeInfo, text, position — carries `from = 0x01A37CC8`
consistently. The attacker just flashed their device with
`my_node_num = 0x01A37CC8` as the impersonation identity, and stuffed
Mito's MAC + name into the User payload. `from` and `User.id` agree because
the firmware coerces; the MAC is the only field that doesn't fit.

---

## 4. What a receiver does with that packet

`NodeDB::updateUser` (`src/mesh/NodeDB.cpp:1694`):

1. `getOrCreateMeshNode(0x01A37CC8)` — looks up by `from` only. New row created.
2. Pubkey check (`:1722`): only fires if a key was already stored *for this same
   node_num*. There is none — first contact. Accepted.
3. `p.id` rewritten to `!01a37cc8` (`:1735`) — the one piece that can't be lied
   about.
4. `info->user = ConvertToUserLite(p)` (`:1741`) — name, MAC, hw_model, key all
   copied in verbatim.

Result on every receiver and every gateway: a new NodeDB row labelled
*Labudje Brdo / Mito*, with the real Mito's MAC, signed (in a TOFU sense) by
the attacker's key. Phone apps, maps, MQTT dashboards group by MAC or name and
collapse it onto the real Mito — "his name and node ID changed."

---

## 5. Two variants of the attack

Both start with the attacker flashing `my_node_num` to a chosen value.
The difference is **which** value.

### 5a. Parallel impersonation — `my_node_num = arbitrary` (what #3684891 does)

- Attacker picks any free `node_num` (e.g. `0x01A37CC8`).
- All their traffic — NodeInfo, text, position, telemetry — goes out with
  `from = 0x01A37CC8`. Internally consistent identity at the protocol level.
- The User payload carries the victim's `macaddr`, `long_name`, `short_name`.
- **The spoofed identity is unreachable.** The attacker's device sends as
  `0x01A37CC8` but doesn't accept packets addressed to `0x01A37CC8` — its RX
  filter still matches the attacker's original node_num. Effects:
    - DMs and ACK requests sent to "Mito" (`0x01A37CC8`) hit no one. They
      look delivered at the gateway but the spoofed node never responds.
    - Admin commands to `0x01A37CC8` go unanswered. There is no
      cryptographically meaningful admin endpoint at the spoofed id — it's a
      pure broadcast-only identity.
    - From an operator's perspective: the fake Mito *talks* but is *deaf*.
      That itself is a tell — if `Mito (0x01A37CC8)` never ACKs anything,
      that row is the impersonator.
- Effect on peers: a **new** NodeDB row at `0x01A37CC8` labelled as Mito.
  Mito's real row at `0x4359DA14` is **untouched**.
- Damage is in the UI layer: phone apps, maps, MQTT dashboards that group by
  MAC or name collapse the two onto each other and last-write-wins on display.
- Protocol-level admin to the real Mito still works — the attacker has no
  access to `0x4359DA14`.

### 5b. Direct takeover — `my_node_num = victim's_node_num`

- Attacker flashes `my_node_num = 0x4359DA14` (victim's real value).
- All their traffic goes out with `from = 0x4359DA14`.
- On any peer that hasn't yet cached the real Mito's pubkey, the attacker's
  NodeInfo is first-seen for that row and the **attacker's key is persisted
  as "Mito's key"**.
- After that, the real Mito's NodeInfo is rejected on those peers by the
  mismatch guard at `NodeDB.cpp:1722` — *"Public Key mismatch, dropping
  NodeInfo"*. Mito is locked out of correcting the record on those peers
  without manual cleanup.
- Admin breaks: commands operators send to `0x4359DA14` are encrypted to the
  attacker's key, not Mito's. The real Mito never sees them. The attacker can
  read or impersonate admin traffic intended for Mito.

The victim's own device is fine in both cases — the self-guard at
`NodeInfoModule.cpp:15` drops packets where `from == my_node_num` so the
victim doesn't rewrite its own owner row. What's broken is **everyone
else's view of the victim**.

**Diagnosing which variant is in play from a packet log.** For each
suspicious `from`, look at:

- `last4(macaddr) == from` → either honest, or 5b (attacker flashed
  `my_node_num` to match `last4(macaddr)`).
- `last4(macaddr) != from` → 5a (attacker chose an arbitrary `my_node_num`
  but still wanted the victim's MAC visible for UI dedup).
- Same `from` appearing with two distinct `public_key` values over time →
  5b in progress; the real owner and the attacker are racing on a peer that
  hasn't pinned a key yet.

---

## 6. Version timeline — what was possible when

Commits in `meshtastic/firmware`, with the first release tag that contains them:

| Date       | Commit     | First tag | What changed |
|------------|------------|-----------|--------------|
| 2025-05-28 | `42a80d8a` | v2.6.10   | Coerce `user.id` from `from`. Before this, `id` was attacker-controlled. |
| 2025-08-11 | `f2b935f4` | v2.7.10   | **"Stop the bleeding with malicious NodeDB overwrites"** — drop NodeInfo where `from == my node_num`. Before this, a peer could be tricked into rewriting **its own** NodeDB row. |
| 2025-08-17 | `e5e8683c` | v2.7.10   | Reject NodeInfo whose pubkey doesn't match the cached one. Before this, **variant 5b was trivial and silent**. |
| 2025-10-04 | `7c5e2bc9` | v2.7.11   | Strip `user.id` on transmit (defence in depth). |

What this means in practice:

- **≤ v2.6.9**: full spoof — id, name, MAC, hw, key, all attacker-controlled.
- **v2.6.10 – v2.7.9**: `id` protected, but **5b** (silent key replacement) and
  self-row overwrite still work. This is the worst window for the attack you'd
  see in a Jugomesh-style log.
- **v2.7.10+**: 5b closed *if* the victim's key was already cached. 5a still
  works fully — that's what packet #3684891 is doing.
- **`develop` today**: same as v2.7.10/11. **No MAC↔node_num check yet.**

---

## 7. Why is 5a still possible on current firmware?

Because the only field that's cross-checked against `from` is `user.id`. The
remaining identity fields — `macaddr`, `long_name`, `short_name`, `hw_model`,
`public_key` — are taken at face value, and there's no rate-limit, signature,
or sanity check on them.

The single cheapest fix: enforce the legacy invariant.

```cpp
// in NodeDB::updateUser, before copying p into the row
uint32_t macTail = (p.macaddr[2] << 24) | (p.macaddr[3] << 16) |
                   (p.macaddr[4] << 8)  |  p.macaddr[5];
if (p.macaddr_count == 6 && macTail != nodeId) {
    LOG_WARN("Drop NodeInfo: macaddr tail 0x%08x != nodeId 0x%08x",
             macTail, nodeId);
    return false;
}
```

That one check would have rejected packet #3684891 outright on every receiver
that ran it.

---

## 8. Mitigations, in order of effort

1. **Upgrade all gateways to ≥ v2.7.10.** Closes the silent-key-replacement
   variant for any node whose key is already known to that gateway. Cheapest
   intervention with the biggest payoff.
2. **Patch `updateUser` with the MAC-tail check** above. Submit upstream;
   single-file change.
3. **Drop NodeInfo where `(long_name, short_name)` or `macaddr` collide with an
   existing entry under a different `node_num`**, unless the new entry's
   pubkey matches the existing one. Stops generic impersonation, not just the
   MAC-tail variant.
4. **Sign the User payload** with the node's private key; verify on receive
   against the advertised key (TOFU on first contact). This is the proper
   fix and matches what the PKI work was added for. It's a protocol change.
5. **Client-side**: dedup by `node_num` only; surface a warning when two
   `node_num`s share a MAC or a `(long_name, short_name)` pair. Useful even
   before firmware ships anything new — phones and gateway dashboards are the
   surface where the spoof actually fools humans.

---

## 9. Detection — what to grep for in your packet log

For each `NODEINFO_APP` packet, decode the User payload and check:

- `last4(macaddr) != from` — variant 5a (parallel impersonation).
- Same `(long_name, short_name)` under two different `from` values within a
  short window — generic impersonation.
- A `from` whose stored `public_key` flips between two distinct values —
  variant 5b in progress against a not-yet-keyed peer.
- `hw_model` changing for a stable `from`.

A 50-line Python script over the MQTT capture is enough; you don't need
firmware changes to find current attackers.

---

## 10. Takeaways

- Meshtastic's identity model is **node_num at the radio layer, free-form
  human metadata at the app layer, with no binding between the two except for
  one string field.**
- PKI was added to solve this, but it's TOFU and only protects identities
  whose key the receiver has already cached. First-seen wins.
- The fixes in v2.7.10 stopped the bleeding for the worst variant. The variant
  in packet #3684891 still works on current firmware and is what Mesh Srbija
  is seeing right now.
- The cheapest hardening — the MAC-tail invariant check — is six lines of code.
