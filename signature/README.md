# RF fingerprinting from the LoRa chirp itself

Working notes + math. Capture under `../samples/`, all derived data in `out/`.

## 0. The capture

`baseband_870111264Hz_14-28-16_13-09-2026.wav` — int16 stereo WAV (I=ch0, Q=ch1),
fs = 2.4 MS/s, fc = 870.111264 MHz, 36.87 s, 88.48 Msamples.
Tuned deliberately off-channel to keep the DC spike out of the signal.

Signal found at **869.525 MHz** (Meshtastic EU868), **SF9 / BW 250 kHz**,
16-symbol preamble + 2 sync + 2.25 downchirp SFD. 10 bursts, SNR 16.5–27.1 dB.

Baseband chain: mix by `F_OFF = 869.525e6 - 870.111264e6 = -586.264 kHz`, then
`resample_poly(5, 24)` → exactly 500 kS/s, i.e. OSR = 2 and `NSYM = 1024`
samples per symbol with no fractional-delay bookkeeping.

## 1. Sync, and why the SFD is not decoration

Reference chirp: `c(t) = exp(j2*pi*(-BW/2*t + K/2*t^2))`, `K = BW^2/2^SF = 1.2207e8 Hz/s`.

Its phase at the end of a symbol is
`phi(Ts) = 2*pi*(-BW/2*Ts + K/2*Ts^2) = 2*pi*(-BW/2*Ts + BW/2*Ts) = 0`,

so a *concatenation* of reference chirps is phase continuous. Multiplying a run
of N identical received chirps by that conjugate reference collapses them into
**one continuous complex exponential**, coherent over N*Ts rather than Ts. With
12 preamble symbols that is 24.6 ms of coherent observation.

A residual sample-timing error `delta` biases that tone by `K*delta`, with
opposite sign for up- and down-chirps:

```
f_up = CFO + K*delta      (preamble, 12 symbols -> precise)
f_dn = CFO - K*delta      (SFD,       2 symbols -> coarse)

CFO   = (f_up + f_dn)/2
delta = (f_up - f_dn)/(2K)
```

So CFO is unbiased for *any* alignment — the SFD is exactly the leg that
decouples carrier offset from arrival time. Two practical notes:

* the dechirped peak magnitude is nearly **flat** against timing error (timing
  just slides the peak bin), so peak-search alignment is a weak metric and
  locked a full chip off on the two weakest packets;
* alignment still has to be good enough that both dechirps stay *clean single
  tones*: a timing error leaves a `delta`-long sliver of the symbol on the far
  side of the chirp wrap, ~BW away, which corrupts the phase fit. `delta` above
  is itself a fine timing estimate, so it is fed back into the window (negative
  feedback — the obvious sign is wrong) until |delta| < 2 us.

Result: 10/10 packets lock, |tau| < 2 us, CFO spread 1697–1826 Hz.

## 2. The chirp as a VNA — done coherently, not with max-hold

An upchirp sweeps `f(t) = -BW/2 + K*t` across the whole channel, so by the
stationary-phase (adiabatic) approximation

```
y(t) ~ A * c(t) * H(f(t))          valid while delay spread << 1/BW
```

Dechirping and removing the CFO tone therefore returns H at 1024 frequency
points across 250 kHz **with no FFT at all** — the sample index *is* frequency:

```
H_hat[n] = y[n] * conj(c[n]) * exp(-j 2 pi f_cfo t_n)
```

Coherently averaging the ~14 identical preamble symbols drives the noise down
as 1/N and keeps the phase.

**This is strictly better than a max-hold.** Max-hold keeps one sample per bin
out of N, its noise floor climbs as sqrt(ln N), and it discards phase. The
coherent average is unbiased with variance ~1/N. (Max-hold does have one
genuine virtue — over a *varying* channel it converges to the upper envelope
and so suppresses fading nulls — but that needs channel diversity, and it is
not what you want on a static bench.)

## 3. How many bits is the squiggle worth?

Split each packet's preamble in half, estimate H(f) independently from each
half. Same transmitter, same channel, same receiver, ~15 ms apart — so any
disagreement is *measurement noise*, assumption-free.

```
measurement noise on |H(f)|   = 0.019 dB rms per smoothed point
between-packet spread, PC1    = 0.538 dB rms   -> SNR 810  -> 4.83 bits
                        PC2   = 0.076 dB rms   -> SNR  16  -> 2.06 bits
                        PC3   = 0.033 dB rms   -> SNR   3  -> 1.00 bits
                        PC4+  = at/below noise
                                                 total ~ 9.0 bits
```

So the in-band response carries **~9 bits**, not 2. The earlier back-of-envelope
was too pessimistic: it assumed ~0.05 dB per-bin accuracy, but coherent
averaging over 14 symbols reaches 0.019 dB, and it is the ratio of structure to
*that* floor which sets the information — a point the log/linear choice cannot
change, since both are monotone transforms of the same measurement.

The honest caveat is not the bit count, it is **attribution**: the split-half
test proves the structure is real and repeatable, but the two halves are 15 ms
apart, so it cannot separate *device* from *channel/position*. PC1 is
essentially the band tilt (spread 1.73 dB/BW, 70x the 0.025 dB/BW noise) — and
tilt is exactly the quantity a multipath channel contaminates.

Measured tilts (dB across the 250 kHz band):

```
#8 -2.00   #0 -0.96   #7 -0.84   #5 -0.67   #9 -0.42
#2 -0.37   #1 -0.35   #6 -0.12   #3 +0.62   #4 +4.78
```

Not two tight clusters — one big bundle plus two outliers. Either there are
more than two transmitters in the air, or a good part of that spread is
position/channel rather than device.

## 4. How many radios? -- two, and they separate cleanly

**Result: 2 radios. 9 packets from one, 1 packet (#3) from the other.**

The nine form a single strictly monotone CFO drift in time:

```
t[s]     CFO[Hz]      t[s]     CFO[Hz]
 5.721   +1770.44    17.314   +1764.53
11.268   +1767.43    17.484   +1764.33
11.495   +1767.31    21.139   +1761.47
15.760   +1764.97    22.842   +1759.33
                     26.699   +1759.12
```

Strictly decreasing, 9 for 9 — P = 1/362,880 by chance. Fitting a line:

```
drift                       = -0.581 Hz/s = -2.4 ppm/hour   (TCXO warming)
residual rms about the line =  0.66 Hz
per-packet CFO precision    =  0.81 Hz
```

The residual is *at* the measurement floor, so a single warming oscillator
explains all nine packets with nothing left over.

Packet #3 sits **32 Hz** off that line = **48 sigma**. Two independent
observations agree: it is 8.7 dB weaker (61.1 vs 69.8 dB median) and 140
symbols long against 60-70 for all the others.

### What made this work

Not a better feature — a better *estimator*. The first attempt dechirped the
whole 12-symbol preamble as one coherent block, and on the two weakest packets
the phase unwrap over 24.6 ms slipped, throwing f_up by 180-260 Hz. That noise
masqueraded as between-device spread (42.9 Hz) and produced a completely
spurious "three relay pairs" story.

Estimating each symbol separately and taking the **median** keeps the averaging
gain but is immune to one bad symbol. Spread collapsed 42.9 Hz -> 10.0 Hz and
the structure fell out immediately. Stage 10's per-symbol trajectory is what
exposed the artifact: the carrier is flat to ~3 Hz across every preamble, so a
260 Hz half-to-half disagreement could not have been the transmitter.

### The temperature objection, revisited

Thermal drift is real and clearly visible here: -2.4 ppm/hour. But it is
**smooth and slow** — 0.58 Hz/s against a 0.81 Hz measurement floor. That makes
it a tracked nuisance parameter, not a barrier: fit the drift, classify on the
residual. It is only a problem if you insist on comparing absolute CFO across
sessions hours apart, with no anchor.

## 5. And the in-band response? It flags the wrong packet

This is the clean test, and it is negative.

```
  #    CFO[Hz]      tilt[dB/BW]   peak[dB]
  #3  +1733.07 (B)     +0.62        61.1     <- provably a different radio
  #4  +1764.97 (A)     +4.78        69.8     <- biggest response outlier
  #1  +1767.43 (A)     -0.35        71.1
  #2  +1767.31 (A)     -0.37        71.0
```

The packet that is provably from the other radio (#3) is unremarkable in tilt.
The packet with by far the largest response anomaly (#4, 4.78 dB/BW, measured
at 360:1 against its own split-half noise) sits dead on radio A's drift line —
same radio as the tight bundle whose tilt is -0.35 dB/BW.

So the ~9 bits in section 3 are real, extremely well measured, and **not device
identity**. They are tracking something else — position, channel, or a
transient interferer. The bit count was never the weak point of the idea;
attribution was.

## 6. Status / next

* The two-radio split rests on CFO alone. Ground truth would still be worth
  having: the Meshtastic header (dest/sender/id) is unencrypted, so demodulating
  to symbols and decoding Gray/deinterleave/Hamming/whitening yields the sender
  NodeID per packet.
* Untested and worth adding: **PA turn-on transient**. Stage 10 already shows
  symbol 0 sits 6-9 Hz low with amplitude 1.5% down on *every* packet, i.e. the
  ramp is visible and repeatable. Channel-invariant, and unlike CFO it does not
  drift with temperature.
* To attribute the response bits, the capture has to break the confound: same
  radios, moved between rounds. See section 7.

## 7. What the next capture needs

Not more radios — more *structure*:

* **Labels.** Transmit from one radio at a time, logged, so every packet has a
  known sender. Without that, any clustering is unfalsifiable.
* **Round-robin, repeated.** A -> B -> C, then repeat the cycle 2-3x. Recording
  A for ten minutes then B for ten minutes confounds device identity with the
  -0.58 Hz/s drift found above.
* **Balance.** 9-vs-1 here. Aim for 50+ packets per radio.
* **Move them.** Same radio, two positions, is the only way to tell whether the
  in-band response tracks the device or the room.
* **Two units of the same model.** Separating a T-Beam from a Heltec is a
  class-level result; separating two identical boards is the actual claim.
