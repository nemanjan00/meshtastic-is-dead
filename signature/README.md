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

## 4. Status / next

* Needed: **ground truth**. The Meshtastic header (dest/sender/id, 16 bytes) is
  *not* encrypted — only the payload is. Demodulating to symbols and decoding
  Gray/deinterleave/Hamming/whitening yields the sender NodeID per packet, which
  turns "I found clusters" into "the clusters match the senders".
* Worth adding: **PA turn-on transient** from symbol 0 (rise time, overshoot).
  Channel-invariant, and far less temperature-sensitive than CFO — which is the
  main objection to leaning on the oscillator.

## Files

```
01_survey.py    WAV open, 1 ms power envelope, burst segmentation  -> out/bursts.npy
02_params.py    occupied bandwidth + wideband spectrogram
03_spec.py N    baseband spectrogram of burst N
04_sync.py      alignment, CFO/timing via the up/down pair          -> out/sync.json
05_response.py  coherent H(f) per packet                            -> out/resp.npz
06_analyze.py   PCA / effective DOF / pairwise distance             -> out/response.png
07_bits.py      split-half noise floor, bits per mode               -> out/bits.png
lib/lora.py     shared DSP
```
