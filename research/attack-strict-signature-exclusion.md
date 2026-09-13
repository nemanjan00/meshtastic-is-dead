# Attack: permanent exclusion of un-upgradeable nodes via STRICT packet-signature policy

**Status:** verified against firmware `v2.8.0` (tag `v2.8.0.7239fe8`), `src/mesh/Router.cpp`.
**Class:** availability / persistent denial-of-service + hardening footgun.
**Affected victims:** every node that cannot produce an XEdDSA packet signature —
i.e. all firmware older than 2.8, and any hardware that cannot be updated to a
signing build (EOL boards, flash-constrained variants). Pre-2.5 nodes are hit
hardest (see below).

## Summary

2.8 adds a per-node **receive** policy, `config.security.packet_signature_policy`,
with three values (`config.pb.h:406-412`):

```
PACKET_SIGNATURE_POLICY_COMPATIBLE = 0   // accept unsigned
PACKET_SIGNATURE_POLICY_BALANCED   = 1   // drop unsigned only from KNOWN signers
PACKET_SIGNATURE_POLICY_STRICT     = 2   // drop ALL unsigned non-PKI packets
```

Setting a node to **STRICT** makes it drop every unsigned packet it receives,
with a single exemption for PKI-encrypted payloads. A legacy node cannot sign,
so a STRICT neighbour discards all of its broadcasts **and refuses to relay
them**. Push STRICT to the relays of a mesh (one remote admin write, persisted
across reboot) and every un-upgradeable node is permanently and invisibly
partitioned off — including for public/broadcast traffic.

## Mechanism (code)

`checkXeddsaReceivePolicy()` — `Router.cpp:727`. For a packet with no signature
field (what every pre-2.8 sender emits):

```cpp
} else {                      // no XEdDSA signature present
    if (p->pki_encrypted)
        return true;          // ONLY exemption
    if (strict) {
        LOG_WARN("Drop unsigned packet from 0x%08x in Strict signature mode", p->from);
        return false;         // STRICT: drop everything unsigned
    }
    ...
}
```

The rejection propagates as a drop that is **not delivered and not relayed**:

- decode path: `perhapsDecode()` returns `DECODE_POLICY_REJECT` (`Router.cpp:1077-1078`);
- `handleReceived()` treats it as undecodable and sets `skipHandle = true`
  (`Router.cpp:1494-1503`) → the packet is never processed or forwarded;
- routing-auth path for already-decoded ingress rejects identically
  (`Router.cpp:821` → `RoutingAuthVerdict::REJECT`).

So a STRICT node is not merely deaf to a legacy node — as a relay it becomes a
wall. A single STRICT hop breaks multi-hop propagation past it.

**NodeInfo is included.** A legacy node's NodeInfo is unsigned; the first-contact
bootstrap path requires a valid XEdDSA signature
(`verifyFirstContactNodeInfo`, `Router.cpp:703`, calls `crypto->xeddsa_verify`),
which a legacy node cannot provide. Under STRICT its NodeInfo is dropped, so the
node never even appears in the STRICT node's DB — it is invisible, not just
muted.

## Why pre-2.5 nodes are the worst case

The only STRICT exemption is `p->pki_encrypted`. Pre-2.5 firmware predates PKC
and has **no Curve25519 keypair at all**, so it can never send a PKI-encrypted
packet. Result under STRICT:

| Node firmware | Can XEdDSA-sign? | Can send PKI DM? | Traffic surviving a STRICT neighbour |
|---|---|---|---|
| pre-2.5      | no  | no  | **none — 100% dropped** |
| 2.5 – 2.7    | no  | yes | PKI direct messages only; all broadcasts dropped |
| 2.8+         | yes | yes | all |

A pre-2.5 node is therefore *completely* removed from any mesh whose relays are
STRICT: no position, no telemetry, no channel text, no NodeInfo, no presence,
no relay of its packets. It has no recovery path, because the fix — signing —
requires firmware it cannot run.

## Preconditions (honest)

The policy is a node-local **receive** setting, so the attack is "make victim
receivers/relays STRICT". Ways to do that:

1. **Remote admin write.** `packet_signature_policy` rides in `SecurityConfig`
   and is applied by `AdminModule::handleSetConfig()` (`AdminModule.cpp:868`),
   saved to `SEGMENT_CONFIG` (reboot-persistent). Admin auth is required:
   an `admin_key` PKC match (`AdminModule.cpp:184-189`) or the legacy admin
   channel (`AdminModule.cpp:177`). So the practical attacker is: a holder of a
   leaked/rotated admin key, anyone on a shared/default admin channel, or a
   compromised admin node — pushing STRICT to as many relays as it can admin.
2. **Operator footgun.** An operator who enables STRICT as "security hardening"
   silently and permanently evicts every legacy/un-upgradeable node on the mesh,
   with no warning that this is the consequence and no floor that keeps them
   reachable.
3. **Malicious build.** `USERPREFS_CONFIG_SECURITY_PACKET_SIGNATURE_POLICY`
   (`NodeDB.cpp:1062`) bakes the policy into firmware — a hostile distributor of
   a popular community build could ship STRICT by default.

This is not a remote-unauthenticated exploit. It is an availability regression:
the protocol provides **no lower bound** guaranteeing that un-upgradeable nodes
stay reachable once an admin (malicious or careless) sets STRICT, and the effect
is permanent, persistent, and invisible to the victim.

## Impact

- Targeted or blanket, permanent removal of a class of nodes (all pre-2.8, or
  specifically all pre-2.5) from a mesh, for **public/broadcast** traffic, not
  just private.
- Survives victim reboot (victim isn't the one holding the config; the STRICT
  receivers are, and their setting is persisted).
- Self-inflicted variant: routine hardening bricks legacy fleets. In
  infrastructure meshes with EOL relay hardware this is a real outage class.
- Stealth: dropped at the relay, logged only as `LOG_WARN` on the STRICT node;
  the victim sees silence, not a rejection.

## Suggested mitigations (for the disclosure)

- Never let STRICT drop **NodeInfo**/presence — keep unsigned identity beacons
  visible (even if flagged unverified) so nodes don't vanish silently.
- When an admin sets STRICT, surface a client notification enumerating the nodes
  it will silence (nodes with no `HAS_XEDDSA_SIGNED` bit heard recently).
- Consider a per-node allowlist / grandfather bit so specific un-upgradeable
  nodes can be exempted from STRICT rather than the policy being all-or-nothing.
- Document STRICT's "excludes all pre-2.8 (and totally excludes pre-2.5)"
  consequence in the setting's help text.

## Reproduction sketch (bench)

1. Mesh of ≥3 nodes: a pre-2.5 sender S, a relay R (2.8), a receiver D (2.8),
   S out of direct range of D so traffic must transit R.
2. Baseline (R,D = BALANCED/COMPATIBLE): S's position/text/NodeInfo reach D.
3. Admin-write `security.packet_signature_policy = STRICT` to R (and D).
4. Observe: S disappears from D's node list; no broadcast from S is delivered or
   relayed by R (`"Drop unsigned packet ... in Strict signature mode"`); reboot
   S and R — behaviour persists.
