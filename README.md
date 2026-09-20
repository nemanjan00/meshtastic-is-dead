---
title: "Meshtastic is dead, long live meshtastic"
author:
  - "Nemanja Nedeljkovic (nemanjan00)"
  - "Aleksandar Stojic (Gonzo)"
date: "BalCCon 2026"
fontsize: 10pt
lang: en-US
mainfont: "Hack Nerd Font"
sansfont: "Hack Nerd Font"
monofont: "Hack Nerd Font Mono"
aspectratio: 43
classoption:
  - aspectratio=43
header-includes:
  - \usepackage{fontspec}
---

## About nemanjan00

 * I like to take things apart

 * Sometimes put them back together

 * Reverse Engineering, RND and DevOps @ The Dead Internet Company (ex Constellation)

 * I do not fucking curse

 * \strike{\small My opinions do not reflect my employer's opinion}

 * My employer is cool and does not care what I say

## About Gonzo

 * Aleksandar Stojić — codename Gonzales or Gonzo

 * Electronics and RF radio tech have been my passions ever since I was a kid

 * Messing around with hardware and the radio spectrum is pretty much me

## About this presentation

 * All skill levels

 * Stack is dissected from the bottom up

     * Batteries (attacks) included

 * Conceptual attack

     * Easy to reproduce, hard to fix

 * Live demos

     * Not all shown for time's sake; rest as PoC in the repo

 * Power on for fun

 * Mostly my own findings

     * Others reached the same conclusions independently

 * Questions at end

## Disclaimers

 * "Destructive" (needing full erase) attacks will not be performed on audience nodes

 * Expect message history and node list to be poisoned

 * If you prefer for them to stay clean, power off your node (no fun approach)

 * Do not be a dick: only mess with your own nodes and networks

# Meshtastic

## What is Meshtastic

 * Textual communication

 * Decentralized communication

 * Long-range

 * Operates under ISM or ham bands

     * Under ISM, no license needed

     * Under ham, no encryption allowed

 * Open source

 * Cheap hardware

 * Low power, off-grid (battery / solar)

     * Forward compatibility is mandatory — inaccessible nodes must keep operating

 * Kind of private

     * Broadcast or direct messages

     * Encrypted or not encrypted

## Use cases

 * Emergency communication

     * Power outage

     * Cyber attack

     * Large scale events like concerts or protests

     * Remote area communication

 * Uncensored comms, mostly resistant to takedown

## Serious topics only

\begin{center}
\includegraphics[height=0.74\textheight,width=0.95\textwidth,keepaspectratio]{pics/serious-topics.jpg}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize ...what actually travels the mesh}
\end{center}

## Topology

\fitfig{figures/topology.tex}

# Attack surface

 * Remote

     * RF

     * MQTT

 * Local

     * Bluetooth — mostly protected with PIN

     * USB / Serial — serial can be locked, but the lock is bypassable

         * Lock only disables the app console; esptool enters ROM download mode and dumps raw flash

         * Prefs are plaintext protobufs → channel PSKs, WiFi/BT creds, PKI private + admin keys, lock PINs (`dump_prefs.py`)

     * WiFi (if enabled, from LAN) — completely unprotected

# RF

## LoRa

 * Long-range communication

 * Slow — averages noise for better SNR (decodes below the noise floor)

 * Small packet size limit

     * Influences some design choices

 * Built-in error detection and correction

 * Chirp spread spectrum modulation

## Modulation parameters

\fitfig{figures/presets.tex}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize Long Fast = Meshtastic default}
\end{center}

## Frequency

\fitfig{figures/regions.tex}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize EU\_868 = our region \quad·\quad some countries also have local region codes for regulation}
\end{center}

## Building the network

 * Largest solar / off-grid Meshtastic mesh in Serbia

     * founded by Gonzo & Junior

 * 100 km+ range → heavily upgraded hardware

     * stock boards weak in noisy RF / at distance

\begin{center}
\includegraphics[height=0.40\textheight]{pics/meshserbia.jpg}
\end{center}

::: notes
Quick question: how many of you have a tiny LoRa board on your desk running
Meshtastic, thinking you've built an unbreakable, off-grid encrypted mesh?
Good news and bad news. The good news: we are the minds behind what is now the
largest Meshtastic network in Serbia — a fully solar-powered mesh that's
completely off the grid. To build this and push well over 100 kilometers, we
had to heavily upgrade the standard hardware — standard commercial boards just
aren't built for noisy RF environments or maximum distance.
:::

## Installing the network

\begin{center}
\includegraphics[height=0.72\textheight,width=0.95\textwidth,keepaspectratio]{pics/rooftop-camping.jpg}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize sometimes we just hope nobody asks us what we are doing up there}
\end{center}

## Where we actually want them

\begin{center}
\includegraphics[height=0.60\textheight,keepaspectratio]{pics/spot.jpg}\hspace{0.6em}%
\includegraphics[height=0.60\textheight,keepaspectratio]{pics/spot-2.jpg}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize wind-turbine nacelle · mountain peak — line-of-sight for kilometres (this is where the 100 km comes from)}
\end{center}

## The RF front-end

 * Node = microcontroller + LoRa RF transceiver chip

 * chip → TX / RX traces → RF switch → band-pass filter

     * stock band-pass filter: poor in noisy RF

 * better filtering essential

     * cavity filters: great, but heavy / big / costly / slow

::: notes
At its core, a typical node is a microcontroller and a dedicated LoRa RF
transceiver chip. On the board the RF chip has two separate traces coming out —
one for Transmit (TX), one for Receive (RX). Both go into an RF switch
controlled directly by the chip, and from there the signal passes through a
band-pass filter that really doesn't perform well in noisy RF environments.
Because of this cheap, simplified design, better filtering was essential for our
network. At first we tried building custom cavity filters — yes, they work
great, but they proved way too heavy, big, expensive, and time-consuming to
build.
:::

## Spot the modification

\begin{center}
\includegraphics[width=0.95\textwidth,height=0.62\textheight,keepaspectratio]{pics/spot-the-filter.jpg}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize a stock Heltec Wireless Paper — our RF hack is already on it. Spot it.}
\end{center}

## Spot the modification — closer

\begin{center}
\includegraphics[width=0.92\textwidth,height=0.62\textheight,keepaspectratio]{pics/spot-the-filter-2.jpg}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize closer — right by the SX1262 LoRa chip, on its RX path}
\end{center}

## The SAW filter hack

\fitfig{figures/rf-chain.tex}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize ultra-compact 3$\times$3\,mm SAW mounted on the RX trace alone — dramatically cleans up the receiver without killing the output power}
\end{center}

::: notes
So we switched to ultra-compact 3 by 3 mm SAW filters. To prevent insertion
loss on our transmit power, we mounted the SAW filter directly onto the RX trace
alone. That was a true hardware-hack masterpiece — it dramatically cleans up the
receiver side without killing the output power.
:::

## Installed inline on the RX trace

\begin{center}
\includegraphics[width=0.9\textwidth,height=0.62\textheight,keepaspectratio]{pics/filter.jpg}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize the reveal — RX trace cut, the SAW dropped in-line, ground pads scraped and tinned by hand}
\end{center}

## The filter, circled

\begin{center}
\includegraphics[width=0.9\textwidth,height=0.62\textheight,keepaspectratio]{pics/filter-showdown.jpg}
\end{center}

::: notes
:::

## Antenna & VNA

 * Dedicated resonant antenna, tuned to target freq

     * no multi-band compromise

 * short, high-quality coax (20 cm ideal)

 * mm precision — resonant wavelength, not size

 * tune with a VNA → impedance / reflection / phase

 * placement = line-of-sight; an obstacle's **RF shadow** kills signal

::: notes
Beyond the PCB, your antenna setup is critical. You need a dedicated, resonant
antenna tuned strictly to your target frequency — no multi-band compromise
antennas. Between the board and the antenna use high-quality coaxial cable, as
short as possible, ideally around 20 cm. And I know what you're thinking —
"sure, it depends on who's measuring." But joking aside, millimeter precision
matters immensely at these frequencies: size actually doesn't matter, it's
strictly about resonant wavelength. To get it right you'll need a VNA — a Vector
Network Analyzer — which injects a sweep signal to measure impedance, reflection,
and phase so you can tune the antenna perfectly. Finally, placement: RF
propagation at these frequencies behaves almost like light. If your eyes can't
see it, your node probably can't cover it — any shadowing object will badly
degrade your signal.
:::

## Reading the VNA — S11 sweep

\fitfig{figures/vna-s11.tex}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize a resonant antenna dips deep at its target frequency — a few mm of length slides the dip off-band}
\end{center}

## Tested from the weirdest places

\begin{center}
\includegraphics[height=0.60\textheight]{pics/plane.jpg}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize Meshtastic node to the window at cruising altitude — Gonzo, moments before nearly getting arrested}
\end{center}

# HackMesh

 * Our Meshtastic multitool — one device runs every attack in this talk

 * Cheap off-the-shelf hardware: LilyGo T-Pager / Heltec Wireless Paper (ESP32-S3 + LoRa)

 * Three front-ends, one command set

     * on-screen UI · web dashboard (its own WiFi AP) · USB serial

 * Live packet analyzer: RF dissect + decrypt (keyring, 1-byte PSK bruteforce) + capture / replay (microSD)

 * The attack box: Node Blast, Impersonate, Ghost ACK, Squat, Covert, DF, BINGO, Crash, Relay, Route poison…

 * Open source — every PoC in the repo

# MQTT

 * Bridges distant parts of the network (a shortcut)

 * Publishes telemetry, location, version, and other info

 * Redundancy, or connecting multiple networks

 * Can also be JSON, not just protobuf

# Low level data

## Channels

 * Basically a **group chat** — everyone with the key is in it

 * Technically just a `name` + `key` pair (the key *is* the membership)

 * One primary channel

 * Multiple secondary channels

## RF level packet

\begin{center}
{\color{draculaComment}\ttfamily\tiny FF FF FF FF\,\,6D E3 CE 51\,\,ED CA C8 AD\,\,63\,\,1F\,\,00\,\,6D\,\,24 56 6D 2A 6F 94 A1 D9 1D AD}
\end{center}

\vspace{0.2em}

\fitfig{figures/rf-packet.tex}

# Low level attacks

 * Nothing on this layer is verified

     * e.g. a message can be replayed with a different `from` / `to`

 * `from` is spoofable (until 2.8)

 * `channel` is vulnerable to collision

 * `id` is vulnerable to replay

     * Not instant — enough messages or enough time must pass for the id to be forgotten

 * `relay_node` can be spoofed

 * `hop_limit` can be manipulated so only nearby nodes hear the message

 * `hop_limit` to `hop_start` ratio can be faked (forge apparent hop distance)

## Impersonate

 * Send **one** text message with an arbitrary `from` → shows up as *any node*

 * The talk's first law, proven live: **nothing on the RF header is verified — `from` is just a claim**

 * Pick any node from the Node DB (or a random id); `to` = broadcast

     * channel key needed only to be *readable* — LongFast is public, so everyone reads it

 * Forge `from` = the victim's **own** id → lands in their store as if *they* sent it (thread-view gaslighting)

 * The seed of everything later: spoof `from` → poison NodeInfo → steal the PKI identity

## Channel collision

\fitfig{figures/channel-hash.tex}

## Replay DoS

 * Dedup (`PacketHistory`) — bounded recency cache on *unencrypted* `(from, id)`, ~100–300, before decrypt

 * Tiny window → replay your capture from the start, all re-accepted → re-flooded

 * Bump `hop_limit` to max (7 — a 3-bit field) → each replay floods the whole mesh

 * Dedup is the only loop-breaker; 100+ in flight overruns it → re-accepted mid-flight

 * Duty-cycle cap localizes it — but `override_duty_cycle` (often on) removes the guard

## A node appears

 * `BigBoobs69` showed up on the mesh

 * We *had* to know who was behind it — for strictly scientific reasons

::: notes
A node called BigBoobs69 showed up on the mesh. Gonzo and I wanted to know who
it was — for entirely unknown reasons.
:::

## What we pictured

\begin{center}
\IfFileExists{pics/pamela.jpg}{\includegraphics[height=0.58\textheight]{pics/pamela.jpg}}{{\color{draculaComment}\ttfamily\large [ drop pics/pamela.jpg — Baywatch run ]}}
\end{center}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize Gonzo is\ldots old \quad·\quad and yet the same image came to both our minds}
\end{center}

::: notes
And here's a joke — Baywatch, Pamela Anderson running down the beach. If I
didn't already tell you, Gonzo is... old. And yet the same image came to both
of our minds.
:::

## BINGO — know when it's in range

 * Full-screen alert + haptic buzz on a **direct** frame from the target

     * direct = `hop_limit == hop_start` — 0 hops, heard straight from the sender

 * optional RSSI threshold — only fire when it's *close*

 * beacon pings neighbours so they reveal themselves on first contact

::: notes
So we built BINGO — to know when the node is in range. It's a full-screen alert
plus a haptic buzz that fires when a direct frame arrives — someone is right
here. Relayed copies are ignored on purpose: they carry the relay's signal, not
the target's.
:::

## Direction finding — actually find it

 * RSSI fox-hunt: point the antenna, walk, watch the signal climb

 * passive (listen for its traffic) or active (1-hop traceroute probe)

 * audio: RSSI → pitch + pulse rate (Geiger-style), Yagi on a second radio

::: notes
Then we built DF — to actually find the node. Point a directional antenna, walk,
and watch the RSSI. You can do it passively by listening for its traffic, or
actively by probing it with a one-hop traceroute and measuring the reply. The
audio maps signal strength to pitch and pulse rate so you can hunt by ear.
:::

## What we found

\begin{center}
\IfFileExists{pics/ron.jpg}{\includegraphics[height=0.62\textheight]{pics/ron.jpg}}{{\color{draculaComment}\ttfamily\large [ drop pics/ron.jpg — Ron Swanson ]}}
\end{center}

::: notes
And what we found... Ron Swanson, touching his mustache.
:::

# Cryptography

 * AES-CTR — public / channel messages

     * 128-bit or 256-bit, picked by key length (16 or 32 bytes)

     * 1-byte "key" = index into a firmware-baked default PSK

         * Copy the public 16-byte default key, then `last_byte += index - 1`

     * Shorter keys just zero-padded up to 128/256-bit

 * PKI — direct messages (DM) and Admin

     * X25519 keypair (256-bit) — really **ECDH (Diffie–Hellman)**, not encrypt-to-pubkey

     * shared secret = *your private × their public* → SHA-256 → AES-256-CCM

## Key and nonce

 * AES-CTR (channel)

     * Key = the expanded PSK (no derivation)

     * IV is calculated, not random — `id` (8 B) ‖ `from` (4 B) ‖ zeros

         * 8 B slot (2^64) but `id` is a fixed32 → only 2^32 (~4.3 billion)

         * Fully deterministic — repeats whenever `id` repeats

 * PKI

     * Key = SHA-256( X25519(our private, their public) )

     * Nonce = `id` ‖ random 32-bit extra-nonce ‖ `from`

# Crypto attacks

## Broadcast

 * Default key is public — default channel traffic is readable by anyone

 * No integrity (CTR, no MAC) → bit-flip plaintext in place (until 2.8)

     * e.g. flip the `want_response` bit in `bitfield` (last field → fixed offset from end) → force a reply, amplify the replay DoS

 * No signature → forge whole messages (until 2.8)

     * hold the (public) key + no auth → craft a valid broadcast with any `from`: spoof / impersonate any node

 * No forward secrecy — static PSK, never rotates

## Tamper without the key

 * AES-CTR has no MAC → flip a **ciphertext** bit → the same bit flips in the plaintext

     * you never decrypt → **no channel key needed**

 * Offsets are predictable: the 16-byte header is plaintext, protobuf fields sit at known places

 * Blind edits on a foreign mesh's own traffic:

     * `id` (header bytes 8–11) → rewrite → "fresh" to dedup → replay it

     * `bitfield` (fixed offset from end) → set `want_response` / `OK_TO_MQTT`

     * NodeInfo `public_key` (end-32) → XOR garbage → identity DoS, or swap in *your* key → impersonation

## Direct

 * Static long-term X25519 keys → no forward secrecy

     * Shared secret is identical for every message between two nodes

     * Compromise one private key → decrypt all past and future DMs

     * Key stored on the device; USB / serial unprotected → harvest now, decrypt later

 * Weak RNG feeds the random extra-nonce and the key-verification number (fixed in 2.8 — now drawn from the hardware RNG with a CSPRNG fallback; the entire 2.7.x line is affected)

 * Before 2.5.0 — no real PKI

     * DMs used the channel PSK (public on the default channel)

     * Direct messages were readable by anyone

# Data & payload

## Protobuf

 * Length-delimited, strongly-typed wire format (tag — length — value)

 * Firmware uses nanopb — static buffers, compile-time max sizes, no malloc

     * Bounds-checked decode; unknown / extra fields skipped safely

 * Skipping unknown fields → forward compatibility — old and new nodes interoperate

 * Resistant to classic parser exploits — overflows, type confusion

 * Malformed input → decode fails cleanly, not memory corruption

 * So attacks live at the semantic layer, not the parser

## Data message

\fitfig{figures/data.tex}

\begin{center}
{\color{draculaComment}\ttfamily\scriptsize On the RF path most fields are empty — a real text packet is just portnum + payload (+ bitfield)}
\end{center}

## Decoded example

\fitfig{figures/decode-walk.tex}

## MQTT level packet

\begin{center}
{\color{draculaComment}\ttfamily\tiny msh/EU\_868/2/e/MediumFast/!336ab919}
\end{center}

\vspace{0.2em}

\fitfig{figures/mqtt-packet.tex}

# Data attacks

 * Channel is not an isolation boundary

     * Per-node state (NodeDB) is keyed by `node_num` — global, not per-channel

 * Any state-updating message applies regardless of the channel it arrived on

 * Inject from any channel a bridge node shares — the victim's channel is irrelevant

 * Instances: NodeInfo, position, telemetry, neighbor info

     * NodeInfo is the deep example below

## Position privacy

 * Channel `position_precision` fuzzes your location — masks low bits, snaps to a grid cell

 * But **direct** position packets weren't clamped → sent at **full GPS precision**

 * Ask a node for its position directly → exact coordinates, despite the fuzz setting

 * De-anonymises a node that thinks it's hiding — fixed #8640

 * *(prior work — found online)*

# Routing attacks

## Ghost ACK

 * A want-ack DM waits for a **"delivered"** — a tiny `Routing` reply naming the DM's id

 * You never decrypt the DM — its **id + sender are plaintext** in the header

 * The match is just **(sender, id)** — *not the channel*, and `from` isn't checked

     * so forge the "delivered" on **public LongFast** → it kills a DM on a **private** channel whose key you don't even have

 * Sender sees "delivered", stops retrying — it never arrived (or forge a **failure** instead)

 * Inject over RF **or from the internet via MQTT** — no proximity needed

## Route Poison

 * Since 2.6, DMs are **next-hop routed** — each node caches one `next_hop` per destination (learned from traceroute)

 * Forge a traceroute **response** with `route[] = [victim, US, target]`

     * 2.6–2.7: `updateNextHops` writes *your* byte as the next hop — **no validation**

 * **Intercept**: point it at yourself → see the DM's metadata, relay or drop it (payload stays E2E-encrypted)

 * **Blackhole**: point it at nobody → DMs die (until the reliability layer floods as a fallback)

 * **Fixed in 2.8** — learns a next hop only when it matches `relay_node` (the real relayer); MQTT-injected is dropped

     * …but barely matters: in practice you're isolating a **neighbour** anyway — and a neighbour *is* the real relayer, so the guard is satisfied

## Squat — preemptive dedup poisoning

 * Dedup is the weapon: relays drop a repeat `(from, id)` — read from the **plaintext header, before decrypt**

 * On every heard packet, instantly re-send its **verbatim 16-byte header** with a garbage payload

     * you TX on RX; relays only rebroadcast after a random back-off → you win the race

     * the real packet arrives a moment later → "duplicate" → dropped, never processed or relayed

 * **No key needed** — the header is plaintext, the payload never has to decode

     * hop fields copied verbatim → the real packet can't escape via the hop-limit-upgrade path

 * Bonus: hearing the squat makes CLIENT relays cancel their own queued rebroadcast too → suppressed twice

# Covert channel

## Talk over a mesh you aren't part of

 * Two nodes chat **over someone else's mesh** — no PSK, nobody there opts in

 * Borrow two identities the mesh already knows (harvested from plaintext headers)

 * Message = a **PKI-shaped DM**: `from=X`, `to=Y`, channel hash `0`, payload under *your own* key

     * relays can't read PKI DMs anyway → they just check the shape and **flood it**

     * the real `Y` tries to decrypt, fails, drops it as routine noise — no alarm

     * your peer listens promiscuously and decrypts with the shared key

 * Reaches exactly as far as a real DM between X and Y would

 * Same primitive is a **DoS**: spray PKI-shaped packets → every relay floods them unread → burns airtime / duty cycle, no key needed

## Three cloaks

 * **No mesh key** → the PKI-DM shape above (`PRIVATE_APP` + `CV` magic) — flooded, unread

 * **Mesh key known** → ordinary channel DM with an **unknown portnum**

     * no module claims the portnum → silently dropped (the Chat tool already does this)

 * **Stego telemetry** → hide the text in a protobuf **unknown field** of a normal Telemetry broadcast

     * decoders skip unknown fields (forward-compat) → **invisible in every standard tool**, shows as plain telemetry

 * Only a parser that keeps unknown fields sees it (protokai / our analyzer's "HIDDEN FIELDS")

# NodeInfo

## The User model

\fitfig{figures/nodeinfo.tex}

## NodeDB

 * Each node keeps a local table of every node it has heard

 * One entry per `node_num` — the `User` + position + metrics + `last_heard`

 * Persisted to flash — survives reboot

 * Bounded — `MAX_NUM_NODES` (10 / 100 / 150 by board)

 * Every `NODEINFO_APP` received updates the sender's entry

# NodeInfo attacks

## Node identity

 * A node is just what the user thinks a node is

 * Identity — name, short name, MAC, hw_model, key — is free-form

 * Multiple nodes can share an identical identity — everything but the `id`

## Deanon: the MAC in plain sight

 * `User.macaddr` — deprecated since 2.1.x, still in the proto… and **still on the air** (2.8 checked)

 * `NodeDB` copies the radio's real MAC into `owner` → every NodeInfo broadcast carries it verbatim

     * the zero-fill only happens in the *phone-facing* reconstruction (NodeInfoLite → User) — RF keeps it

 * A hardware ID that outlives every identity change

     * rename, renumber, rotate the key — the MAC still follows the device

 * OUI → chip vendor; the default node id is **derived from** the MAC → self-confirming anchor

 * Joins the datasets: RF sightings ↔ MQTT gateway logs ↔ wardriving DBs

     * one device → one person → everywhere it was ever heard

## Poisoning the NodeDB

 * Inject a NodeInfo for **any** node → it lands in **every peer's** NodeDB (global, not per-channel)

 * Overwrite that node's name / role / position / **pubkey** everywhere

 * Temporary — until the real node re-broadcasts

     * …unless you make it **stick**: first-seen key, or flood-evict (later)

 * Signing (2.8) would authenticate NodeInfo — but unreleased

## Node Blast: the rickroll

 * **Node Blast** = flood a peer's NodeDB with fake nodes…

 * …named after Rick Astley's finest work

     * *Never gonna give you up · never gonna let you down · never gonna run around and desert you…*

 * Their whole node list **is** the rickroll

## Poisoning the actual node

 * Send a node its **own** NodeInfo → it adopts it and keeps broadcasting it

 * v2.6.10 — `user.id` overwritten to match `from` → only the id *string* (name / role / node_num still)

 * v2.7.5 — drop NodeInfo where `from == my_node_num` → closed

 * v2.7.12 — `user.id` also stripped on relay (hardening)

## Forced renumber

 * Identity is one variable — `my_node_num` (drives both `from` and `user.id`)

 * Only `pickNewNodeNum()` writes it, at boot — it renumbers if your id is held by a **different MAC**

     * later firmware compares the *pubkey* here, not the MAC — harder to forge

 * Send the node a self-NodeInfo (`from` = it) with a **foreign MAC**

     * pre-v2.7.5 it lands in the node's *own* row — no self-guard

 * Next reboot (solar watchdog) → foreign MAC on its own id → **renumbers to a random id**

     * `random()` = ESP32 hardware RNG → unpredictable, can't be targeted

 * Saved to flash → permanent; the node is now unreachable at its real id

 * Fixed v2.7.5 — drop NodeInfo where `from == my_node_num`

## Timeline

\fitfig{figures/spoof-timeline.tex}

## Takeover

 * Win first contact: send the victim's NodeInfo (`from` = victim) with **your** pubkey, before any peer has the victim's real key

 * The v2.7.6 TOFU guard then makes it stick: once a key is cached, a mismatched key is dropped

     * your key is cached first → the victim's real key now mismatches → dropped → locked out

 * DMs to the victim are now encrypted to **your** key → you read them

     * admin is unaffected — it checks a separate `admin_key` list, not the NodeDB key

 * Ironically v2.7.6 — meant to protect keys — is what makes it permanent

 * Fails only if the peer already cached the victim's real key — then *your* key is the one rejected

## Eviction takeover

 * The pubkey guard only protects an *already-cached* key — so evict it

 * NodeDB is bounded: `MAX_NUM_NODES` = 10 / 100 / 150 (by board)

 * Flood unique keyed fake NodeInfos to fill it

     * Eviction drops keyless nodes first, then the oldest keyed, unverified node

     * A quiet victim (old `last_heard`) gets purged — key and all

 * First contact again → send victim's NodeInfo with your key → takeover

 * Revives the v2.7.6-closed takeover by removing its precondition

 * Immune: favorite / ignored / verified — all local, can't be spoofed

## Ham bypass

 * Root: on seeing the (spoofable) `is_licensed` flag, a peer **wipes that node's stored pubkey** (ham = no PKI)

 * Spoof a node as **ham** (`is_licensed`) → peers switch its entry to the **shared key**, not its pubkey

     * DMs to it now readable by anyone — a forced downgrade (CVE-2025-55292)

 * Ham-cycle it: PKC → ham (**key cleared**) → PKC with **your** key

     * the empty-key state slips past the TOFU guard → your key set (CVE-2025-55293)

 * Another TOFU bypass alongside eviction

 * **Fixed** (both CVEs) — firmware no longer clears/overwrites a stored key; mismatch dropped

 * *(prior work — found online)*

## MITM relay

 * Run the takeover on *both* sides — sit between Alice and Bob

 * Evict each cached key (flood), or win first contact → inject your key

     * as "Bob" to Alice, and as "Alice" to Bob

 * X25519 is symmetric → both shared secrets resolve to you

     * you already hold Alice's and Bob's real keys (their NodeInfo)

 * Decrypt → read / modify → re-encrypt to the real party — relay both ways

 * Read the mesh (MQTT sees all traffic) + craft any `from`

 * Defeated only by SAS verification — verified nodes can't be evicted

## Cross-channel

 * NodeDB is keyed by `node_num` — **global, not per-channel**

 * `channelIndex` only records the reply channel (`info->channel`) — no isolation

 * Attacker on channel A spoofs a node that lives on channel B

     * no need to share channel B with the victim

 * Any node carrying **both** channels applies the spoof

## Cross-channel — impact

 * Resets `info->channel` → **non-PKI unicast** rides a channel the node isn't on → **goes nowhere** (DoS, even on 2.8)

     * never PKI, always channel-directed: **traceroute · NodeInfo · position · ACKs** (+ keyless-node DMs, ham)

     * PKI (text/telemetry/admin to a keyed node) = channel 0 → unaffected

 * Works for ~any state-updating message — position, telemetry, … not just NodeInfo

 * Composes with eviction → flood-evict + take over a victim on a channel you never touch

 * **You can fully DM-impersonate someone you can't even talk to**

## Red key icon

 * The phone app flags a node **red** when its pubkey changes — the vendor's client-side backstop

 * On a mismatch it **wipes** the stored key to empty (`NodeManagerImpl`), not keep the original

 * Empty key → `!hasPKC` → the *next* NodeInfo is accepted as fresh TOFU

 * So **double-inject** your key (mismatch, then again) → the node goes **green, trusting it**

 * The detection re-opens the TOFU window instead of locking it

 * Fix merged for **2.8.2** (PR #7118, days ago) — **unreleased; 2.8.1 (latest) is still vulnerable**

## The fix

 * Root cause: identity is **unauthenticated** — `from` / `node_num` / MAC are just claims

 * No cheap fix — MAC is spoofable, so `node_num == last4(MAC)` is trivially beaten

 * Real fix = **sign packets** (XEdDSA), landing in 2.8 — but:

     * not released yet; mixed meshes still accept unsigned (downgrade)

     * doesn't cover routing / acks or replay

 * The **PKI pubkey** is the only real identity anchor

     * …yet the client that flags a changed key was itself broken until (unreleased) 2.8.2

## …but 2.8's identity is 32 bits

 * 2.8 anchors identity: `node_num == crc32(public_key)` **+** an XEdDSA signature

     * first-contact trust checks both (`verifyFirstContactNodeInfo`)

 * `crc32` is **32-bit, non-crypto** → **grind** a keypair until `crc32(pubkey) == victim's id`

     * ~2³² keygens — hours on a CPU, minutes on a GPU

 * Now you're a **valid, signed** node at the victim's id — the signature doesn't help

 * Get in first → peers trust your key; the real victim's NodeInfo drops as a mismatch → **locked out of their own id**

## 2.8 signs the sender, not the envelope

 * The signature covers only `from` + `id` + `portnum` + **payload**

 * **Unsigned: `to`, `channel`, `hop_limit`, `relay_node`, `next_hop`** — the whole routing header

 * So the addressing/routing layer stays forgeable **even on signed packets**:

     * redirect a genuine signed packet — rewrite `to`, still verifies

     * hop manipulation · Route Poison (`next_hop`) · relay spoofing — untouched

     * Ghost ACK too — sign `from` + `request_id`; `to` needs no signature

# Takeaways

 * Dissected bottom-up — every security layer fell

     * header / routing, channel crypto, PKI, application, identity

 * The one layer that held: **protobuf** — it wasn't securing anything, just encoding

 * The breaks are **design / semantic**, not the parser — the few memory bugs were peripheral (TAK, store-forward)

 * Most aren't fixable without breaking compatibility

     * sign NodeInfo, MAC the channel, random nonces, real key exchange — all wire / trust changes

 * The trade-off *is* the vulnerability: frictionless, interoperable, off-grid — vs secure

# Long live meshtastic

 * A decentralized network can be manipulated

 * But it self-heals — you cannot fully take it down

 * People notice, react, tune their settings, make it work

 * Broken at every layer — and it prevails anyway

# Contact

\vspace{1.5em}

\begin{center}
{\ttfamily\Large\textcolor{draculaForeground}{Questions?}}

\vspace{2em}

{\ttfamily\large\textcolor{draculaPink}{nemanjan00}}

\vspace{0.3em}

{\ttfamily\large \textcolor{draculaComment}{X}\quad\href{https://x.com/nemanjan00}{@nemanjan00}}

\vspace{0.3em}

{\ttfamily\large \textcolor{draculaComment}{email}\quad\href{mailto:nemanjan00@gmail.com}{nemanjan00@gmail.com}}

\vspace{1.4em}

{\ttfamily\large\textcolor{draculaPink}{Gonzo}}

\vspace{0.3em}

{\ttfamily\large \textcolor{draculaComment}{email}\quad\href{mailto:djsale@gmail.com}{djsale@gmail.com}}
\end{center}
