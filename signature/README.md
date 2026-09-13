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

## 6. Second capture (14:51:19) -- two radios at 43 sigma

48.8 s, 7 packets. This one has proper structure:

```
radio A   #3 #5    CFO +1663.14 +- 1.22 Hz    t = 35.82, 43.88
radio B   #4 #6    CFO +1706.14 +- 0.30 Hz    t = 38.34, 45.07
          #0 #1 #2 CFO +2359 .. +2420         t = 1.69, 13.77, 26.06
```

A and B are **43.0 Hz apart** (0.049 ppm) with ~1 Hz internal scatter — a ~43
sigma separation — and they **alternate in time**: A, B, A, B. That is two
radios taking turns, exactly as you'd expect from two units on a bench.

The other three sit ~700 Hz away at 12.08 and 12.29 s spacing — a periodic
beacon from a more distant node, i.e. the capture already contains a third
transmitter without recording one.

Note the absolute numbers cannot be compared with capture 1 (main group at
+1764 Hz): the two sessions are 23 minutes apart and the *receiver's* reference
moved between them. Within a session, relative CFO is rock solid; across
sessions you need an anchor.

### Fix needed to get here

The LoRa SFD is 2.25 downchirps, so depending on alignment the symbol after it
is part data. Stage 11 was blindly taking symbols `sfd` and `sfd+1`, and on
three packets the second one was data — throwing f_dn by 7 kHz and 23 kHz.
Scoring each candidate by its down-dechirp peak-to-mean and keeping only strong
ones collapsed the spread from 2138 Hz to 349 Hz and the groups fell out.

## 7. The labelled test of the response idea

With CFO-derived labels there are finally *known* groups, which turns the
question from "do packets cluster?" into "does the response separate radios
known to be different?"

Capture 2, radios A vs B:

```
tilt          A: -2.05, -2.39   (mean -2.22)
              B: -1.50, -0.63   (mean -1.06)
full |H(f)|   same radio: 0.100, 0.273 dB     different radio: 0.124 .. 0.752 dB
              measurement floor: 0.132 dB
```

There is a real trend — A's two packets are each other's nearest neighbours at
0.10 dB, well inside the 0.132 dB floor — but it **overlaps**: #6 (radio B) is
closer in response to #0 (a different radio entirely) at 0.124 than to its own
partner #4 at 0.273. Nearest-neighbour classification fails.

Capture 1 is worse — flatly negative:

```
tilt                F = 0.08          (between-group sd 0.515, within 1.805)
full |H(f)|   same radio mean 0.515 dB   different radio mean 0.544 dB
```

Same-radio and different-radio distances are indistinguishable. The feature
carries ~9 bits of very well-measured information and essentially none of it is
device identity.

## 8. The VNA method done properly: vector, linear, whitened

Sections 5 and 7 collapsed the response to a scalar (tilt) for the F-test, and
stage 13's full-vector attempt used an *unweighted* Euclidean distance in dB.
Both are the wrong way to run this. Done properly:

* **Vector, not scalar.** Expand the response on Legendre polynomials across the
  band -- magnitude L1..L6 and phase L2..L6 (phase c0/c1 dropped: those are
  residual CFO and residual timing, both nuisance). 11 dims, well conditioned,
  unlike 960 correlated raw points.
* **Linear, not log.** Fit |H| normalised to unit mean. The noise on H is
  additive and roughly Gaussian in the complex plane, so it stays homoscedastic
  in linear magnitude, while the log transform stretches it wherever |H| dips.
  It creates no information -- the two are monotone images -- but it is the
  correct error model to fit under, and it shows:

```
unwhitened nearest-match, capture 2:   log 2/7, A/B separable=False
                                       lin 5/7, A/B separable=True
```

* **Whitened, not raw.** Divide each axis by how much that coefficient varies
  *within one radio*, measured from capture 1's 9 same-radio packets.

With all three, the A/B pairing comes out right:

```
VNA vector, robust whitening:  #3A->#5A OK  #5A->#3A OK  #4B->#6B OK  #6B->#4B OK
                               same-radio 3.10   different-radio 6.60   separable
dropping the tilt term:        same-radio 2.88   different-radio 6.78   (slightly better,
                               consistent with tilt being the channel-contaminated axis)
```

So the method matters, and the earlier negative was partly my sloppiness.

## 9. But it still fails the test with actual power

Capture 2 has **n=2 per radio**. Four points in two pairs -- getting the right
pairing is 1 of 3 possible pairings, **p = 1/3**. Suggestive, not evidence.

Capture 1 has n=9 from one radio plus one packet (#3) from another, which is a
proper one-class novelty test:

```
                        same-radio leave-one-out distances      #3 (different radio)
full VNA vector   0.7 0.7 1.0 1.1 1.2 1.4 1.5 7.7 11.5                7.5   rank 8/10
VNA minus tilt    0.6 0.6 0.7 1.2 1.2 1.5 1.6 7.8 12.0                7.8   rank 8/10
CFO (detrended)   0.0 0.0 0.2 0.3 0.4 0.7 0.9 1.0 2.1 sigma          48.2 sigma
```

**Two same-radio packets are more anomalous than the different radio.** The VNA
vector cannot tell them apart, however it is whitened.

The reason is in the within-radio table, and it is the number that settles the
whole argument:

```
feature      within-radio sd   measurement noise   ratio
mag_L1            0.0188            0.0027          6.9
mag_L2            0.0067            0.0015          4.6
ph_L5             0.0045            0.0004         12.1
ph_L6             0.0048            0.0006          8.1
```

Every response coefficient wanders **1.7x to 12x above its own measurement
noise within a single radio**. The ~9 bits from section 3 are real and the
measurement is excellent -- but the quantity being measured is not stable per
device over 21 seconds on a static bench. The bits describe the link, not the
radio.

## 10. Looking at the actual curves (out/compare_c1.png, out/ripple.png)

Plotting reference / same-radio / different-radio overlaid, linear and log,
shows something the RMS metric had hidden: the two same-radio packets that
wrecked the stage-15 novelty test (#4, #8) are **large but smooth** -- pure
tilt/curvature excursions -- while the different radio (#3) is **small but
rippled**. Those are physically different things and should not be summed:

* a multipath channel with delay spread tau ripples |H| with period 1/tau. Over
  a 250 kHz window anything under ~4 us of delay spread can only make a smooth
  tilt or gentle curvature.
* a device's own filter chain would contribute structure that does not care
  where anyone is standing.

So the response was split at degree 3 and each part tested separately.

### Smooth part: large, and not device

```
capture 1 tilt, all one radio:  #4 +4.78   #8 -2.00   rest -0.1 .. -1.0 dB/BW
capture 2 A vs B:               separates 3/4, margin 1.88x
```

It separates capture 2's A/B -- but A and B are two units sitting in two
different places, so position explains it at least as well as hardware, and
capture 1 shows the same quantity swinging by 6.8 dB/BW within a single radio.

### Ripple: not reproducible even within one radio

The decisive test. If ripple were a filter signature, packets from the same
radio should have *correlated* ripple shapes. Correlating them:

```
capture 1, 9 packets, ONE radio:  same-radio ripple correlation  mean -0.013, max +0.284
capture 2, radios A and B:        same-radio +0.010   different-radio +0.026
```

Zero. Packets from the same radio, minutes apart, share no ripple structure at
all. (Worth recording that the bottom-right panel of ripple.png *looks* like
radio B's two packets share a shape -- they don't: corr(#4,#6) = -0.30. The eye
matches on "both big and wiggly", not on "wiggly in the same places".)

And the reason is mundane: for 7 of the 10 packets the ripple rms (0.0009 to
0.0053 linear) sits at or below the 0.0022 measurement floor. Most of the
visible squiggle in a smoothed |H| plot is noise.

### Which re-prices section 3's nine bits

```
PC1  ~4.8 bits   = the band tilt          -> swings 6.8 dB/BW within one radio
PC2  ~2.0 bits   } above the noise floor  -> uncorrelated between packets of
PC3  ~1.0 bits   }  by 2-4x                  the same radio
PC4+             = noise
```

The bits are really there. They are just not *repeatable per device*, which is
the property a fingerprint needs and the one thing the split-half test could
never check.

## 11. CORRECTION: most of sections 3-10 was my own bug

`05_response.py` was reading `cfo_hz` from `sync.json` -- the **stage-4**
estimate, which has the phase-unwrap failure mode found in section 4 -- instead
of the robust stage-11 CFO. The two differ by up to 53 Hz.

That is not a small error for a coherent average. A CFO error `df` leaves a
residual phase advancing by `2*pi*df*Ts` per symbol = 0.42 rad at 33 Hz. Over
13 preamble symbols that is a full turn, so the coherent sum **cancels itself**:

```
pkt   cfo(stage4)  cfo(robust)   tilt_incoh   tilt_coh@stage4  tilt_coh@robust
# 0     1751.69      1770.44      -0.0422        -0.0900          -0.0465
# 3     1697.40      1733.07      -0.0410        +0.0556          -0.0411
# 4     1732.07      1764.97      -0.0408        +0.4222          -0.0452
# 8     1733.51      1759.33      -0.0469        -0.1900          -0.0539
```

|C| ~ 0.14 for #4. With 86% of the signal cancelled, what survives is noise
shaped arbitrarily across the band -- and *that* was the "response varies wildly
between packets" result. The giveaway was the one thing that did not move:
per-symbol |H| is identical for #0, #4 and #8 (stage 19, out/diag_persymbol.png).
A drifting environment moves every packet; a discrete fault moves some.

### After the fix

```
                            before        after
split-half noise          0.019 dB      0.007 dB
between-packet PC1        0.538 dB      0.012 dB
total bits                  9.02          1.63
tilt, all 10 packets   -2.0 .. +4.8   -0.45 .. -0.58 dB/BW
```

**~98% of the response variation was the artifact.** The measurement is now far
better than it was, and all ten packets look the same.

### Which changes the verdict's reasoning, not the verdict

Ripple briefly looked like it separated #3 (rank 10/10). It does not -- #3 is
the weakest packet by 8.7 dB, and its ripple scales with its noise:

```
pkt  ripple(lin)  noise(lin)  ratio        pkt  ripple(lin)  noise(lin)  ratio
# 3    0.00214     0.00237     0.90        # 2    0.00082     0.00059     1.39
# 7    0.00093     0.00096     0.97        # 0    0.00078     0.00072     1.09
# 6    0.00088     0.00079     1.11        # 4    0.00074     0.00083     0.89
```

Ratio ~1 for every packet. The ripple **is** the noise floor; there is no
structure under it at this SNR.

So the response still does not fingerprint these radios -- but not because "the
channel swamps it", which is what sections 9-10 claimed on the strength of
corrupted data. The real reason is the plain one from the start: across 250 kHz
at 869.5 MHz (fractional bandwidth 2e-4) every radio's chain is flat to within
~0.012 dB, and that is at the noise floor of a 25 dB-SNR packet.

Lesson worth keeping: an artifact that scales with a per-packet nuisance
parameter is indistinguishable from a per-packet fingerprint. Both of my wrong
answers had that shape.

## 12. Capture 3 (15:19:32) -- the VNA method works

87 s, 17 packets. Burst detection was also fixed here: it had been thresholding
*wideband* power over 2.4 MHz while the signal occupies 250 kHz, throwing away
~9.8 dB of processing gain. Filtering to the channel first dropped the detection
floor 8.6 dB -- which is the difference between seeing a distant node and not.

### At least six transmitters

```
A  #13 #15            +1809.02 +- 0.16 Hz    t 67.2, 70.7
B  #8 #10 #12 #14     +1842.03 +- 4.41 Hz    t 35.0, 40.7, 64.6, 69.4
C  #3 #5 #9 #11       +1869.55 +- 3.36 Hz    t 13.0, 17.8, 39.9, 44.0
D  #0 #1 #2 #6        +1903.01 +- 10.11 Hz   t 6.4, 9.9, 10.4, 20.6
E  #16  +2497.79      F  #7  +2528.78        G  #4  +3838.78
```

Not one radio drifting: adjacent-in-time packets jump 32-39 Hz in under a
second (#9->#10, 0.81 s, -36.9 Hz), far too fast for the -0.58 Hz/s thermal
drift measured in capture 1. The groups interleave in time, which is what
breaks the confound in the next section.

### Device or environment?

```
pairs < 10 s apart (environment held nearly fixed):
  same radio      n= 6   response distance 0.0205 +- 0.0063 dB
  different radio n=16   response distance 0.0429 +- 0.0109 dB   -> 2.09x

same radio, > 30 s apart:   0.0216 dB   vs   0.0205 dB close in time
```

Two things follow. Same-radio packets agree to **0.0205 dB**, which is *below*
the 0.0274 dB measurement floor -- they are identical within noise. And moving
30+ seconds away changes that by 5%, so the environment contributes almost
nothing on these timescales. What separates packets is which radio sent them.

### Classification from the response alone

Labels from CFO (never from the response). Hide one packet, build each radio's
mean response from the rest, ask which radio it looks like:

```
accuracy 10/14 = 71%        chance 25%        P(>= by chance) = 3.4e-4
confusion:  A->D:2   B->B:3,C:1   C->C:4   D->D:3,A:1
CFO alone, same test: 14/14
```

Both A errors are radio A, which has only 2 packets so leave-one-out gives it a
single training example. On B/C/D the response scores 10/12.

**So the in-band response does carry device information.** It is weaker than
CFO -- 71% vs 100%, and the per-packet margins are only 1.1-1.9x -- but it is
real and it is not the environment.

### What sections 3-11 got wrong, and why

Every earlier negative was measured on responses corrupted by the stage-4 CFO
(section 11). With the fix the measurement floor went 0.019 -> 0.007 dB on
capture 1, and on capture 3 the same-radio response distance sits *below* the
floor instead of scattered across it. There was never enough headroom to see a
0.03 dB device term through a 0.4 dB artifact.

### The one confound left

Each radio sits at a different place, so hardware and position are still
entangled. The time tests rule out the environment *changing*, not position
*differing*. For fingerprinting fixed mesh nodes that distinction may not
matter; for identifying a radio that moves, it decides everything. One capture
settles it: the same radio transmitting from two positions.

## 13. How sure are we?

Controls run after the 71% claim, because three confident conclusions in this
session were already wrong.

### Confound controls (same classifier, different feature)

```
                      all 14        A/B/C only (power matched within 1.6 dB)
RESPONSE |H(f)|        10/14                 9/10
time only               5/14                 4/10
SNR only                8/14                 5/10
peak power only         7/14                 3/10   <- chance
random vector            1/14                  -
```

SNR and power score above chance on the full set only because group D is 7 dB
louder than the rest. Restricting to A/B/C removes that cue and every confound
falls to chance while the response goes UP to 9/10.

```
free permutation (A/B/C)      null mean 3.03   P(>= 9) = 0.0008
time-blocked permutation      null mean 4.52   P(>= 10) = 0.0033   (all 14)
```

### The circularity worry, and the control that settles it

H(f) is computed *using* each packet's CFO, and the labels *are* the CFO groups.
Stage 24 measured the sensitivity: **the response moves 0.010 dB per Hz of CFO
error**, and our CFO uncertainty is 1.77 Hz -- which accounts for essentially
all of the 0.0247 dB same-radio distance. The between-radio distance is
0.0399 dB, needing ~4 Hz equivalent. Only 2.3x the uncertainty, so a
CFO-proportional estimator bias could in principle manufacture the groups.

Regressing the CFO out (stage 25) drops classification to 6/10, p = 0.116 -- but
that test is confounded by construction: the labels are CFO groups, so it
removes 93.1% of the variance and cannot distinguish artifact from real signal.

Stage 26 is the decisive version. Multiply each real packet by
`exp(+2j*pi*30*t)` -- a pure carrier shift of exactly the between-group
separation, changing nothing about hardware, channel or noise -- and push it
through the same estimator:

```
7 of 10 packets: CFO recovers 30.00 Hz exactly, response shift 0.00000 dB
3 of 10 packets: CFO recovers 31.4 Hz (+1.4 Hz bias), response shift 0.013-0.023 dB
mean response shift = 0.00592 dB = 14.8% of the 0.0399 dB between-radio distance
```

**The CFO route cannot manufacture the observed separation.**

### Confidence, claim by claim

```
at least 6 transmitters, separated by CFO              ~99%
the response distinguishes these transmitters          ~85-90%
that signal is HARDWARE, not position                  ~40%
it would work across sessions / on a moved radio       ~25-30%
```

The first is solid: 1.77 Hz precision against 27-690 Hz separations, with
sub-second 35 Hz jumps that no drift can explain. The second survives every
control run. The third and fourth are **untested**, not supported.

### What is genuinely weak

* **n = 10 packets, 3 radios**, one with only 2. Single capture, no replication.
* **The device term is 0.031 dB** after removing the CFO-noise floor in
  quadrature -- roughly 1.8x that floor. Thin.
* **CFO and response are heavily collinear here** (93.1% of response variance is
  linear in CFO). The injection control argues the causation runs the right way,
  but statistically the two cannot be fully separated in this dataset.
* **Position and hardware are completely entangled.** Every radio sits somewhere
  different. The time tests rule out the environment *changing*; nothing rules
  out positions *differing*.
* **Prior track record in this session: 3 for 3 wrong**, each time a processing
  bug that manufactured structure aligned with a per-packet nuisance parameter.

### The one capture that would settle it

Same radio, two positions, 10+ packets each, interleaved with a second radio
left stationary. If the response follows the radio, it is hardware. If it
follows the position, it is a localiser -- still useful, but a different claim.

## 14. RETRACTION: the response result does not survive the data symbols

Section 12 claimed the in-band response identifies radios (71%, then 9-10/10 on
A/B/C, p<=0.001). Extending the estimator to the data symbols -- which should
only have helped -- destroyed it, and explained why.

### Using the data symbols

A LoRa data symbol of value s is the base upchirp cyclically shifted by s chips,
so rolling the received symbol by +s*OSR puts its samples back in frequency
order and the ordinary dechirp recovers H(f). s comes from the folded dechirp
peak taken relative to the preamble's own bin. Data starts 2.25 symbols after
the SFD, and each symbol needs de-rotating against the preamble estimate.

One gate matters: **amplitude, not dechirp quality**. The window runs past the
end of the packet, and the last one or two "data symbols" are mostly noise yet
still score peak/mean ~13 and ~4 -- sailing through a qmin of 3. Their |H| lands
0.9-6.7 dB out, and two such symbols in forty doubled the error of the whole
average. Gating on |h| relative to the preamble fixed it: noise fell 1.79x
(0.0269 -> 0.0150 dB), against a predicted 1.93x.

### And the signal vanished

```
   W    preamble only        data only            preamble+data
  33   9/10  1.62x p=0.000    3/10 1.00x p=0.63    7/10 1.20x p=0.030
 257  10/10  2.20x p=0.001    4/10 0.97x p=0.38    7/10 1.30x p=0.044
```

Robust across every smoothing width for the preamble; flat chance for the data.
Same hardware, same band, same channel, more symbols, lower noise -- and no
separation at all. S21 cannot do that.

### The mechanism

```
dcfo[Hz]   preamble estimator   data estimator   ratio
     1        0.01003 dB          0.00370 dB      2.7x
     5        0.05051 dB          0.00256 dB     19.7x
    10        0.10414 dB          0.00312 dB     33.4x
```

The preamble estimator's error grows **linearly** with CFO error; the data
estimator is **flat**. A residual CFO error leaves the same phase ramp on every
preamble symbol, so it accumulates coherently and distorts |H| -- the section-11
mechanism again, at 0.010 dB/Hz. A data symbol's ramp gets rolled by s*OSR with
s effectively random, so across 40 symbols the distortion averages away.

At our 1.77 Hz CFO uncertainty that is a 0.0178 dB preamble artifact against an
observed 0.0399 dB between-radio distance -- 45% of it directly, and the
grouping variable IS the CFO. The stage-26 injection test had shown the
estimator recovers an injected 30 Hz exactly for 7 of 10 packets but with a
+1.4 Hz bias on 3, which is the systematic component needed to cluster it.

**Conclusion: the in-band response does not fingerprint these radios.** The
cleanest estimator available says so.

### What still stands

The CFO results are unaffected -- they never depended on the response. Stage 26
verified the CFO estimator itself against injected ground truth. Six or more
transmitters, 1.77 Hz precision, 27-690 Hz separations, sub-second 35 Hz jumps
that no drift explains, and capture 1's nine-packet single-radio drift line with
residual at the measurement floor.

### The pattern, four times now

Every wrong answer in this project had the same shape: an artifact that scales
with a per-packet nuisance parameter, indistinguishable from a per-packet
fingerprint.

```
1. phase-unwrap slips in the coherent CFO block  -> fake "relay pairs", fake radios
2. stale stage-4 CFO in 05_response.py           -> fake response variation (98% of it)
3. wideband burst detection                      -> missed distant nodes entirely
4. CFO-sensitive preamble-only response          -> fake device separation
```

The general defence is the one that finally worked here: build a second
estimator of the same quantity with a *different* sensitivity to the suspect
nuisance parameter, and require both to agree. Split-half, permutation tests and
confound controls all passed on #4 and none of them could have caught it --
because they all reused the same estimator.

## 15. UN-RETRACTION: the section-14 dismissal was wrong

Section 14 blamed the preamble result on CFO sensitivity. That reasoning does
not survive testing.

### The CFO objection is correct

A CFO error shifts the frequency mapping by 30 Hz out of 250 kHz, and for a
coherent average `H_avg(n) = H(f_n) exp(j2pi df t_n) (1/K) sum_k exp(j2pi df k Ts)`
the bracket is independent of n, so `|H_avg| = |H| |C|` -- a flat scale factor,
removed by mean-normalisation. Synthetic confirmation:

```
  noise/signal   dcfo=1Hz   dcfo=5Hz   dcfo=10Hz   dcfo=30Hz
        0.00      0.00000    0.00000    0.00000    0.00000    <- noiseless
        0.10      0.00139    0.00710    0.01501    0.11470
        0.20      0.00268    0.01369    0.02912    0.23831
```

Noiseless sensitivity is exactly **zero**. The measured 0.010 dB/Hz is entirely
noise-mediated: as |C| shrinks the signal is attenuated and the noise is not.

### And a CFO artifact cannot cluster

Simulating 3 radios with **identical** hardware, differing only by 30 Hz of CFO,
with each packet's CFO estimated with a random 1.77 Hz error plus a per-group
bias:

```
bias 0.0 Hz/group:  same 0.0619  diff 0.0616  ratio 0.996x
bias 1.4 Hz/group:  same 0.0622  diff 0.0623  ratio 1.002x
```

CFO error adds scatter, never groups. **The section-14 mechanism is dead.**

### The roll is also exact

```
noiseless round-trip, s = 0, 1, 37, 241, 445, 511  ->  0.000000 dB every time
averaged over 38 random symbol values             ->  0.000000 dB
two synthetic packets, same hardware, different data, nsr=0.10 -> 0.024 dB
```

which fully accounts for the real data-only 0.0315 dB. No excess scatter, no bug.

## 16. Where it actually stands: two estimators that disagree

```
preamble-only   9-10/10,  margin 1.6-2.2x,  p <= 0.001,  robust over W = 11..257
data-only        3-4/10,  margin 1.00x,     p = 0.4-0.7
```

Both are now validated: the roll is exact, the CFO artifact is ruled out, every
confound control passes, and the data estimator has enough sensitivity that a
0.031 dB device term should have shown at ~1.4x margin (it is 7 SE short of
that). So this is not a power failure and not a known bug.

Two estimators of nominally the same quantity disagree, and that is precisely
the condition under which this project has been wrong four times. The claim is
**unresolved**, not established and not refuted.

What would resolve it, in order of value:
1. **Same radio, two positions.** Settles hardware vs position, which is
   untouched either way.
2. **More packets.** n=10 over 3 radios, one with 2, is too thin to arbitrate.
3. **Find what is physically preamble-specific.** Stage 34 showed the tilt
   ordering persists into the data, so it is not a simple turn-on transient --
   but the full curve shape was never compared preamble-vs-data per radio.

## 17. Status / next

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
