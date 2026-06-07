# Why the attacked node's ID changed

A causal walkthrough. Every step is in stock Meshtastic firmware — no custom
code on the victim is required. Line references are to the tree this was
written against (`develop`, mid-2026).

---

## The one fact everything hinges on

A node's identity lives in **a single variable**: `myNodeInfo.my_node_num`.
Everything the device transmits derives from it:

- **TX packet `from`**
  `Router.cpp:197` → `p->from = nodeDB->getNodeNum()`
  `NodeDB.h:205` → `getNodeNum() { return myNodeInfo.my_node_num; }`

- **NodeInfo `User.id` string**
  `NodeInfoModule.cpp:120` → `strcpy(u.id, nodeDB->getNodeId().c_str())`
  `NodeDB.cpp:1918` → `snprintf(nodeId, …, "!%08x", myNodeInfo.my_node_num)`

Both read the same variable. So the observation *"every packet from the
attacked node carries the new id"* has exactly one possible cause:
**`my_node_num` itself was changed on the device.** It is not a display
glitch, not a spoofed payload field — the actual identity variable flipped.

---

## What is allowed to write `my_node_num`

Exactly one place in stock firmware: `pickNewNodeNum()` (`NodeDB.cpp:1124`),
and it runs **on every boot**.

```cpp
// NodeDB.cpp:1103
void NodeDB::pickNewNodeNum()
{
    NodeNum nodeNum = myNodeInfo.my_node_num;   // load saved id
    getMacAddr(ourMacAddr);
    if (nodeNum == 0) {
        // first-ever boot: derive from MAC
        nodeNum = (ourMacAddr[2] << 24) | (ourMacAddr[3] << 16) |
                  (ourMacAddr[4] << 8)  |  ourMacAddr[5];
    }

    meshtastic_NodeInfoLite *found;
    while (((found = getMeshNode(nodeNum)) &&
            memcmp(found->user.macaddr, ourMacAddr, sizeof(ourMacAddr)) != 0)  // the trap
           || (nodeNum == NODENUM_BROADCAST || nodeNum < NUM_RESERVED)) {
        NodeNum candidate = random(NUM_RESERVED, LONG_MAX);   // pick a NEW random id
        if (found)
            LOG_WARN("NOTE! Our desired nodenum 0x%x is invalid or in use, by MAC "
                     "ending in 0x%02x%02x vs our 0x%02x%02x, so trying for 0x%x", …);
        nodeNum = candidate;
    }
    myNodeInfo.my_node_num = nodeNum;
}
```

In plain English the loop says:

> "Look up my own saved id in my NodeDB. If there is an entry there whose
> stored MAC is **not** my hardware MAC, conclude that someone else owns this
> id, and renumber myself to a random value."

This logic exists to resolve honest `node_num` collisions between two devices
that randomly picked the same number. The attacker turns it into a weapon.

---

## The four steps that changed the id

### 1. Poison
The attacker broadcasts a `NODEINFO_APP` packet with
`from = 0x4359DA14` (the victim's real id) and a User payload containing a
**different `macaddr`** than the victim's hardware MAC.

### 2. The victim writes it into its own row
On **pre-v2.7.10** firmware the self-guard does not exist. That guard —

```cpp
// NodeInfoModule.cpp:15, added 2025-08-11 in commit f2b935f4
if (mp.from == nodeDB->getNodeNum()) {
    return false;   // drop NodeInfo claiming to be from ourselves
}
```

— is what *would* drop a packet impersonating our own id. Without it, the
victim runs `updateUser(0x4359DA14, …)` on **its own NodeDB row** and
overwrites the stored `macaddr` with the attacker's. The row is then
persisted to flash (`updateUser` → `saveToDisk`, `NodeDB.cpp:1758`,
throttled to once per minute).

The victim's *live* `my_node_num` is still correct at this point. The damage
is latent — sitting in the saved NodeDB row, waiting for a reboot.

### 3. The watchdog reboots the node
Solar deployment uses a hardware TPL5110-style watchdog. It is
**non-suspendable from firmware**. On the next cycle the device boots and
`pickNewNodeNum()` runs.

### 4. The trap springs
`getMeshNode(0x4359DA14)` returns the poisoned row from step 2. Its stored
MAC ≠ the victim's hardware MAC, so the `while` condition is true. The device
**assigns itself a random `my_node_num`** and saves it.

From this boot onward, every packet the victim sends carries the new random
id, and the `User.id` it advertises matches — because both fields read the
same variable.

The serial log printed the proof at `NodeDB.cpp:1117`:

```
NOTE! Our desired nodenum 0x4359da14 is invalid or in use, by MAC ending
in 0xXXXX vs our 0xda14, so trying for 0x........
```

---

## Why it is permanent

After the renumber, `my_node_num` holds the random value and that value is
saved to flash. On the **next** boot, `getMeshNode(random_id)` finds no
conflicting row — nobody is squatting the random id — so the `while` loop does
not fire. The new id sticks.

The watchdog can reboot the node forever; it stays at the wrong id until
manually repaired. Meanwhile operators keep addressing the original id
`0x4359DA14`, which now belongs to no one, so the node is unreachable.

---

## Why this is a "fire and forget" attack on a solar fleet

Three individually-reasonable mechanisms compose into a remote, persistent,
zero-maintenance identity wipe:

1. **Trust-on-first-use NodeInfo** — any unauthenticated broadcast can write a
   NodeDB row.
2. **Collision-avoidance renumbering** — a node will voluntarily abandon its
   own id if it believes a stranger holds it.
3. **Hardware watchdog reboot** — guarantees the renumber path runs, on a
   schedule the operator cannot disable.

The attacker needs to land **one** packet per victim, ever. No timing, no live
presence, no admin-key compromise. The packet poisons the saved row; the next
sunset-driven reboot does the rest; the result persists across all subsequent
reboots.

---

## One-sentence summary

> The attacker did not change the id directly. He poisoned the victim's **own
> NodeDB row** with a foreign MAC; on the next watchdog reboot the victim's
> collision-avoidance code (`pickNewNodeNum`) saw a "stranger" on its id and
> **renumbered itself** to a random value, then saved that — making the change
> permanent.

---

## What actually fixes it

- **Pre-v2.7.10 is the vulnerable window.** The self-guard at
  `NodeInfoModule.cpp:15` (commit `f2b935f4`, first shipped in v2.7.10) stops
  step 2 — the victim no longer ingests NodeInfo claiming to be itself, so the
  poisoned row is never written, so the renumber never triggers.
- Because the watchdog cannot be suspended, **the only durable remediation is a
  physical reflash to ≥ v2.7.10** plus, per node: clear the local NodeDB and
  zero `my_node_num` (so the next boot re-derives the original id from the MAC,
  `pickNewNodeNum:1108-1110`).
- No over-the-air config change survives the next watchdog cycle if the
  firmware self-guard is absent.
