# Patent screen and licence notes

Done 7 December 2026. This is a screen by the project, not a legal opinion.
It can miss things: patent search by keyword is imperfect, applications are
secret for 18 months after filing, and only the US text was read. Before
selling hardware or anything else where a claim would be costly, have a
patent attorney look at it.

## What was searched

Google Patents, priority date from 1 January 2004 (inventor and assignee
searches) or 1 January 2006 (subject searches).

By inventor or assignee: Robert Orban, Frank Foti, Leif Claesson,
Hans van Zutphen, Thimeo, Telos / TLS Corp, Wheatstone, Reaves.

By subject:

- "composite clipper"; "composite clipping" with FM stereo and pilot
- clipping + multiplex / composite / MPX + pilot + FM stereo + overmodulation or deviation
- clipper + pre-emphasis + overshoot + FM or broadcast
- clipping distortion + masking / psychoacoustic / cancel + peak limiting + broadcast
- repeated or iterative clipping + low-pass + overshoot + peak limiting

## Result

Nothing found, filed since 2004, that claims what the final clipper or the
composite clipper does.

Patents that came up and were read:

| Patent | What it claims | Does AirProc do it? |
|---|---|---|
| US 10,003,422 (Hahn, 2016) "Method for processing an FM stereo signal" | Split sum and difference into overlapping blocks, transform, lower difference-signal spectral lines that are larger than the matching sum-signal lines | No. No block transform, no sum/difference spectral comparison |
| US 7,991,171 (Wheatstone, 2007) multiband processing | Final gain for a band is chosen from the gains of other bands whose frequency is a harmonic relation of it | No. Each of the five bands sets its own gain |
| US 10,574,371 (Wheatstone, 2017) | Aligning analogue FM and HD Radio audio delay from a receiver | No. No HD Radio delay alignment |
| US 9,820,073 (TLS Corp, 2017) | Extracting a common signal from several audio signals | No |
| US 8,488,811 (Dolby, filed 2007, in force until April 2030) "Audio-peak limiting in slow and fast stages" | One wideband gain from peaks over a threshold, slow; then a delay line; then a second, faster gain from peaks over the same threshold inside the delay line | No, but it is the nearest live patent to anything we have. See below |

### The Dolby limiter patent

This is about the look-ahead limiter on the DAB and streaming outputs, not
the clippers. Our limiter is one stage: the gain is the sliding minimum of
the needed gain over the look-ahead window, released and box-averaged. There
is no slower first gain stage working from the same threshold ahead of the
delay. The per-band compressor and limiter before it work on band signals
with their own thresholds, not on the input signal against the ceiling.

Keep it that way: do not add a slow wideband "pre-limiter" tied to the same
ceiling in front of the look-ahead limiter without reading this patent's
claims again.

## Second screen: rotator, multiband AGC, loudness, speech reading, tuning tool

Done 7 December 2026, before these went in. Same limits as above, plus:
Google Patents was refusing requests that day, so claims were read from the
USPTO grant PDFs where they could be opened at all; whether each patent is
still in force (fees paid, assignments) was not checked; expiry dates below
are worked out from the filing date, not looked up.

| Part | Result | What keeps it clear |
|---|---|---|
| Phase rotator | Go | All-pass filters; decades old |
| Multiband AGC | Go, with rules | See the rules below. Nearest: Dolby EP 2632044 / US 8,521,314 (hierarchical control of gain across wideband and bands) |
| Loudness and true-peak meters | Go | ITU-R BS.1770, an open standard |
| Loudness hold | Go, with rules | See the rules below. Nearest: Harman US 9,413,322; DTS US 9,685,921 and US 9,312,829. **A patent attorney should look at these three before anything is sold** |
| True-peak limiting | Go, one flag | Still one stage (the Dolby patent above). See the Amazon note below |
| Multiplex power limit | Go | ITU-R BS.412; the Orban filing of 2001 has expired |
| Speech reading that changes the processing | **Not built** | Dolby US 10,803,879 (to about 2034): classifying audio with confidence values and continuously adjusting a device that modifies the audio from them. See "Speech reading" below, re-read 15 December 2026 |
| `airproc-tune` | Go | See below |

### Rules for the multiband AGC

- The wideband AGC and the band AGCs are two separate stages in series.
  Neither is told what the other is doing.
- A band holds only because of its own level. There is no shared gate from
  the whole programme. (The first version had one; it was taken out.)
- Coupling is between the bands only, as a limit on how far one may sit from
  the average.
- A hold freezes the gain. It never resets it or speeds it up afterwards.
- No detection of events, onsets or content changes the time constants.

### Rules for the loudness hold

- One wideband gain, from the plain BS.1770 short-term reading.
- One fixed rate, the same up and down and the same at all times: no fast
  start, no switching of rates.
- The only hold is a plain level threshold (25 LU under the target).
- It is never connected to the speech reading.

### Speech reading

The detector (`include/airproc/classify.h`) is two published methods from
1996 and 1997 and is shown on the meters. A first version also turned the
level into the compressors and the FM clipper down by a fixed amount on a
bare voice. That was taken out before release because of EP 2979267. Two
others were read and are not what we did: Gracenote US 11,086,591 (needs a
neural-network classifier and a compressor working to a target volume) and
Dolby US 8,195,454 (needs per-band minimum tracking and adaptive thresholds
biased by the speech decision; runs to about March 2029).

Do not connect the reading to any gain, level control or equaliser without
a new look at EP 2979267 and its relatives, preferably by an attorney.

#### Re-read, 15 December 2026

The claims of the family were read again, from Google Patents (its
rendering of the claims, in places through page summaries; the EPO register
refused the request, and each status below is Google's own assumption, not
a legal finding). AirProc is free and open source and is not going to be
sold; that lowers the stakes but is no exemption, because making, using and
distributing are covered as well as selling.

| Patent | Status shown | What the independent claims need | A speech reading that moves the FM clipper drive |
|---|---|---|---|
| EP 2979267 B1 | Revoked (date and ground not seen) | Confidence value per audio type; continuous adjustment of one of four named devices: dialog enhancer, surround virtualiser, volume leveller, equaliser | Not in force. A clipper or limiter was never named |
| EP 3598448 B2 (divisional) | Active to March 2034; maintained in amended form in 2023 after an opposition; fees shown paid in 2026 for GB, DE, FR | One independent claim. Any "audio improving device", but also: a context type of VoIP or non-VoIP as well as content types; a content classifier and a context classifier built on it; confidence values normalised into weights; the parameter set as a weighted sum of one preset value per audio type; continuous | Probably outside: no VoIP context, no weighted sum of presets |
| US 9,842,605 B2 | Active to March 2034 | Any "audio improving device"; a short-term content classifier and a long-term context classifier built on its results; continuous adjustment from a confidence value | Unclear. AirProc's detector is one stage |
| US 10,803,879 B2 | Active to March 2034 | Repeated real-time classification, each with a confidence value; a device that modifies the audio from adjustable parameters; continuous adjustment using weights from the confidence values, positively for one audio type and negatively for another. No device, audio type or classifier structure is named | **Close.** "Drive down as speech confidence rises" reads onto it |
| "Volume leveler controller" family: US 9,548,713 B2, EP 2979358 B1 (same priority date) | Active to March 2034 | Content type with confidence values; continuous adjustment of a volume leveller's dynamic gain, up for informative content and down for interfering. The description defines a volume leveller as keeping playback volume consistent against a target loudness | Unlikely: not a leveller, and the other direction. The later continuation US 12,166,460 claims short-term and long-term gain to a target loudness, with no classification. EP 3190702, EP 3217545 and EP 4080763 of this family were not read |
| US 8,195,454 B2 | Active to about March 2029 | Per-band level change, per-band minimum tracking, an adaptive threshold per band biased by a speech / non-speech decision | No |

What follows from it:

- The rule above stays, and the reason is now US 10,803,879, not
  EP 2979267.
- A two-state switch (speech or not, with a fixed ramp, nothing scaled by a
  confidence value) might be outside "continuous adjustment from confidence
  values". That is a question for a patent attorney; it is not built.
- The adaptive clipper drive (third screen) classifies nothing. It follows
  the clipper's own measured distortion, which is why it backs off more on
  a bare voice. That is what AirProc does instead.

### The tuning tool

| Patent | What its independent claims need | Does the tool do it? |
|---|---|---|
| US 9,654,869 (LANDR, to about 2033) | Automatic mixing in which the processing follows rules, at least one "provided for a plurality of audio tracks" | No. One stereo programme, no rule across tracks, and a search on measurements of the output, not rules driven by features of the input. Note the claim does say "at least one audio track", so being single-programme is not by itself the answer |
| US 11,069,369 (Sony, to about 2038) | A neural network giving model parameters, and gains got by "subtracting the power spectrum from a target spectrum" | No. No neural network; the eight-band difference from the reference is only one term in a score |

EP 3688756 (the European relative of the Sony patent) was not opened.
Keep the tool as it is: no multitrack or stems, no learned model, no
equaliser curve computed straight from a spectrum difference.

### The Amazon limiter patent: open question

US 11,394,356 (Amazon, filed 12 February 2021, to about 2041), "Block-based
audio limiter". Its title and description are about working in blocks, but
claim 1 as granted does not say so: maximum amplitude of the samples in a
time window, found to be over a threshold, a gain from the threshold and
that maximum, a set of gain values from that gain, output from those gains
and the samples. Read word for word, an ordinary look-ahead limiter does
each step, and ours is an ordinary look-ahead limiter. That same breadth is
the reason to doubt it would stand: look-ahead limiters of this kind were
published and sold long before 2021. No prior-art search was done here and
this is not something the project can settle. **Ask a patent attorney about
this one before selling anything.** Mimi Hearing US 11,496,099 was also
read: it needs a backward pass over signal blocks and then a forward pass,
which we do not do.

## Microphone chain

Every block is a design that has been in print for well over twenty years,
which is the life of a patent:

- Equalisers: the bell and shelf formulas in R. Bristow-Johnson's "Audio EQ
  Cookbook" (1990s).
- Band splitting: Linkwitz-Riley crossovers (1976).
- Gate, leveller, compressor and limiter: plain feed-forward gain computers,
  as in Zölzer's "Digital Audio Signal Processing" (1997) and Giannoulis,
  Massberg and Reiss (JAES 2012). The gate's look-ahead is a delay line.
  Bands that open each other (master and slave) are a side-chain link, as on
  analogue gates since the 1970s. Holding a compressor's gain while the
  input is below a set level ("gated" compression) is in broadcast
  processors from the 1970s.
- De-esser: compares the top of the voice with the whole of it and puts a
  bell cut where the top is. Where it is comes from counting zero crossings,
  the oldest pitch estimate there is (1950s speech research).
- Lead voice: ducking, as broadcast desks have done since the 1960s.
- Shared mix: gain sharing, D. Dugan, US 3,992,584 (1976), long expired.

Rules:

- Nothing was taken from any maker's voice processor: no code, no binaries,
  no preset files, no measured curves. Their public feature lists were read
  to decide what to build, nothing more.
- Two built-in voice presets ("Deep and punchy" and "Presenter with a light gate")
  started from settings the authors run on a hardware voice processor of
  their own. The values were read from that unit's documented control port
  and converted by hand to this program's own settings and units; they are
  numbers such as a frequency or a threshold, not code or a file.
- Other makers' preset files are not read. Some are encrypted; getting
  round that is not something this project does.
- Other makers' product and feature names are not used in the program.
- A web search found no patent filed by the maker whose product was the
  yardstick, though its adverts say "patented". A search is not a legal
  opinion; anyone selling this in a box should have one done.

## What the clippers rest on

| Part | Basis | Status |
|---|---|---|
| Clip, then subtract the low-frequency part of the clipped-off signal | US 4,208,548 (Orban, 1980); US 5,168,526 (Orban, filed 1990) | Both expired (the second on 29 October 2010) |
| Low-pass at 15 kHz, then repeated passes that take the overshoot, filter it and subtract it | Repeated clipping and filtering, J. Armstrong, Electronics Letters, 2002; overshoot control in US 4,737,725 (1988) and US 6,337,999 (filed 1998) | Published / expired |
| Composite clipper that filters only the clip products and keeps them off the pilot | US 4,441,199 (1984); US 5,913,152 (1990s); US 6,434,241 (Foti, filed 1999) | All expired |
| 19 kHz notch on digital multiplex clipping | Radioengineering paper, 2007 | Published, not patented as far as found |

## Rules that follow

- A new clipping idea goes in only with a published source more than 20
  years old, or a note here saying it is our own design and what was
  searched.
- Distortion masking by a hearing model went in on 15 December 2026 after
  its own search: see the seventh screen and keep to its rules.
- The speech reading stays a reading. The multiband AGC and loudness hold
  keep to the rules in the second screen above.
- Never look at another processor's code, binaries or presets.

## Third screen: adaptive clipper drive

Done 9 December 2026, before it went in. Same limits as the first screen.

Searched: clipper + masking / psychoacoustic + drive or threshold +
broadcast or loudness; "clipping threshold estimator"; Telos / Omnia
distortion-masking clipper.

| Patent | What it claims | Does AirProc do it? |
|---|---|---|
| US 4,208,548 and US 4,241,266 (Orban, filed 1977 and 1979, expired) | Estimate, from masking in critical bands, how audible the clipper's distortion is, and set the drive into the clipper (or its threshold) from that | Yes. This is what the adaptive drive does, and why it is free to use |
| US 12,457,449 (GN Audio, priority 16 December 2020, granted 28 October 2025, in force) | A "clipping threshold estimator": features of the input (normalised band energies from a filter bank, crest factor, flatness, MFCCs, ...) go into a regression or classification unit that outputs the clipping threshold for a processor feeding a loudspeaker driver | No. Nothing is predicted from features of the input. The clipper's actual output is compared with its actual input and the drive follows that measurement |

Telos describes a psychoacoustically controlled clipper in the Omnia.9 and
Omnia.11 brochures; no patent for it was found.

Keep it that way: the adaptive drive stays a measurement of the clipper's
own distortion fed back into its drive. Do not add a model, trained or
hand-set, that maps features of the input (band energies, crest factor,
flatness, MFCCs) to a drive or threshold without reading US 12,457,449's
claims again.

## Fourth screen: expander, equaliser, bass clipper, HF limiter, input tools

Done 11 December 2026, before they went in. Same limits as the first screen:
three keyword searches, the patents they returned, no reading of every claim.

Searched: FM + "high frequency limiter" + pre-emphasis + variable
pre-emphasis; "bass clipper" + multiband clipper + low-pass + distortion;
dynamic high-frequency limiting + pre-emphasis + look-ahead, 2010 to 2024.

| Stage | What it is | Published before |
|---|---|---|
| Input tools, expander, equaliser | Gain, balance, channel swap and polarity; a downward expander; shelving and peaking filters (the "cookbook" forms) | Textbook; nothing to screen |
| Bass clipper | The lows are split off, clipped on their own and the clipping products low-passed | US 4,412,100 (multiband signal processor with a clipper per band, 1983, expired); US 5,168,526 (low-passing a clipper's distortion and adding it back, 1992, expired); US 5,737,432 (split-band clipper, granted 1998, expired) |
| HF limiter | Less pre-emphasis for a moment when the pre-emphasised signal would be too high | ITU-R BS.642-1 annex 2 (1990) describes the variable-emphasis limiter; US 4,103,243 (1978, expired) and US 5,737,434 (granted 1998, expired) place an HF limiter ahead of a clipper in a pre-emphasised system |

Nothing in force was found for either FM stage. The newest result, US
10,945,074, is about switching emphasis filters on and off without a click
in low-latency filters, not about limiting.

Keep it that way:

- The HF limiter stays one wideband control of how much pre-emphasis the
  signal gets, worked out from the pre-emphasised signal itself. No masking
  model or trained model in its control path without a new search.
- The bass clipper works on left and right, each on its own. Nothing here
  goes near per-band control of the stereo difference signal (US 10,003,422,
  first screen).
- The equaliser is fixed. An equaliser that follows the programme by itself
  is another thing and needs its own search.

## Fifth screen: stereo tools, bass enhancement, codec filters

Done 11 December 2026, before they went in. Same limits as the first screen:
three keyword searches and the patents they returned.

| Stage | What it is | What was found |
|---|---|---|
| Stereo width and mono bass | One fixed gain on the whole left-minus-right signal, and a fixed high-pass on it | US 4,837,824 (Orban, stereophonic image widening, granted 1989, expired) is the gain on the difference signal. US 4,748,669 and its family (SRS, 1988 on, expired) shape the difference signal by frequency and follow the programme; AirProc does neither |
| Bass enhancement | Harmonics made from the lowest octave, the fundamental left alone | US 5,930,373 (Waves "MaxxBass", priority 4 April 1997, granted 1999) is the known patent on replacing low bass with its harmonics. By its dates its term ended in 2017; its status was not looked up in the register. AirProc's shaper is a rectifier and a clipper followed by fixed filters, and does not take the fundamental out or follow loudness curves |
| Codec filters | A fixed low-pass, and a fixed low-pass on the difference signal | US 7,260,225 turns the side channel down by an amount worked out from how many bits the coder needs. AirProc's filters are fixed and do not look at the programme or the coder |
| Output delay, presenter monitor, RDS (AF, RT+, TP/TA), UECP | Delay lines; the published RDS standard (IEC 62106) and the RDS Forum's UECP specification | Nothing to screen |

Keep it that way:

- Width stays one fixed number for the whole difference signal. No width
  that follows the programme, and nothing per band (US 10,003,422, first
  screen).
- The codec filters stay fixed. Nothing that sets them from the audio or
  from a codec's bit demand without reading US 7,260,225.
- Bass enhancement was reworked on 11 December 2026: three fixed bands,
  each through fixed polynomials (2u²−1 and 4u³−3u) on the signal divided by
  its own level. Still no loudness curves and nothing that follows the
  programme beyond level.
- Before bass enhancement gets a dynamic or loudness-matched mode, look up
  the status of US 5,930,373 and its family.

## Sixth screen: declipper

Done 15 December 2026, web search and Google Patents pages only. The same
limits apply as above; legal status is Google Patents' own assumption.

What it is built from:

- Janssen, Veldhuis and Vries, "Adaptive interpolation of discrete-time
  signals that can be modeled as autoregressive processes", IEEE Trans. ASSP
  34(2), 1986: the samples treated as unknown are interpolated from the
  audio either side.
- Abel and Smith, "Restoring a clipped signal", ICASSP 1991: a restored
  sample may not come out below the clipped one. Their own patent on it,
  US 5,331,587 (Stanford, filed 1992), ran its full term and expired in
  May 2012.

Patents that came up:

| Patent | What it claims | Does AirProc do it? |
|---|---|---|
| US 9,426,592 (Google, priority 2013, shown active to about 2034) "Audio clipping detection" | Claim 18: calculate a histogram of the signal, find a local maximum in a range of bins, compare it with a local average of the log-histogram values of neighbouring bins, decide from that whether there is clipping. Claims 1 and 19 add a perceptual-effect step | No, and it must stay that way: see the rule below. Detection only; it does not cover the repair |
| US 8,862,257 / EP 2448204 (Huawei, 2009, active) "Method and device for clipping control" | A per-frame clipping factor stepped by comparing the frame peak with three thresholds, a restoration filter (an all-pass) derived from it, AGC from it | No. No such factor, filter or AGC |
| US 10,127,918 (Amazon, 2017, active) "Methods for reconstructing an audio signal" | Detect a distorted segment, quantise the audio, a generative model recursively predicts samples forward and produces two or more predictions | No. Nothing is quantised and nothing is predicted forward in alternatives: the unknown samples are solved together, once, from both sides |
| US 10,924,078 (Dolby, 2017, active) "Inversion of dynamic range control" | Find the parameters of the DRC model that clipped the signal and expand the dynamic range with them | No |
| US 8,126,578 (Univ. of Washington, 2007) | Iterative linear-prediction repair with "peak rectification" | Closest in method. Shown lapsed in 2016 for unpaid fees; whether it was reinstated was not checked |
| US 9,679,578 (Sorenson), US 8,392,199 (Fujitsu), US 8,422,698 (Sony) | Various | Shown lapsed or expired |

Not done: an assignee or class search. Nothing was found for Thimeo, Telos,
Orban, iZotope, CEDAR or Fraunhofer, which is an absence of search hits, not
proof there is nothing. The claims of all but the Google patent were read
through a page summary, not directly.

Rules for the declipper:

- Clipping is found from the shape of each half-wave (how much of it sits
  near its own peak) and from several such flat tops agreeing on a level.
  Do not build a histogram of sample values to find the clip level, in any
  form: that is what US 9,426,592 claims. A first prototype did; it was
  replaced before anything was written into AirProc.
- Do not quantise the audio or generate alternative forward predictions to
  choose between (US 10,127,918).
- Do not estimate a limiter's or compressor's settings from the audio to
  undo them (US 10,924,078). This rules out "un-limiting" a master by that
  route.

## Microphones: low delay

Added 15 December 2026; no search was run for it. Running a processing
function inside a duplex audio callback with a small buffer is how every
audio workstation and plug-in host has worked since the 1990s (ASIO, 1997;
Core Audio, 2001; JACK, 2002). "Live" removes look-ahead from a gate and a
limiter, which is how both were built before look-ahead existed.

## Tuning assistant

Added 15 December 2026; no search was run for it. It is a person asking a
language model for advice and accepting or refusing each proposed setting.
Kept clear of the speech-reading rule above on purpose: the model is not
given the speech detector's reading, nothing is adjusted continuously or
without a person's request and consent, and no classification of the
programme steers the processing. If it is ever made to act by itself
("watch the meters and adjust"), that is a different thing and needs its own
screen first, starting with US 10,803,879.

## Seventh screen: hearing-model clipper

Done 15 December 2026, before any of it was built; it went in the same day
as `fm.mask` (include/airproc/maskclip.h), off by default. Same limits as the first screen, and two more: Google Patents
began refusing requests part of the way through, so eight subject searches
were run and no more, and their roughly 290 hits were sifted by title before
claims were read. Claims were read from the US Patent Office's own copies.

The question: may AirProc reshape the FM clipper's distortion, band by band,
so that it stays under what the programme masks, in order to clip harder for
the same audible result?

Searched, priority date from 1 January 2004 (inventors) or 1 January 2005
(subjects):

- By inventor or assignee: Robert Orban, Orban; Frank Foti; Leif Claesson;
  Hans van Zutphen, Thimeo; Bruno Defraene; Alexey Lukin.
- By subject: clipping or clipper + masking threshold + psychoacoustic +
  distortion; clipping distortion + masking threshold + spectral shaping;
  "clipping noise" + masking + peak limiting; perceptual clipping or limiter
  + critical band + crest factor; crest factor reduction + masking +
  frequency domain; FM or broadcast clipper + psychoacoustic + FFT;
  loudspeaker clipping + masking threshold + limiter; clipping + distortion
  signal + subtract + filter bank + gain per band.

Result: no patent was found, filed since 2004, that claims taking the
distortion a clipper adds and reducing it per frequency band against a
masking threshold worked out from the programme. No patent on a clipper was
found from Orban, Foti, Claesson, van Zutphen or Thimeo in that period at
all. Telos and others describe such clippers in their brochures; that is not
a patent.

Read, because they were the nearest:

| Patent | What it claims | Would the planned clipper do it? |
|---|---|---|
| US 9,225,310 (iZotope, now Native Instruments; priority 8 November 2012; in force until 27 June 2034) "Audio limiter system and method" | For a stretch of audio: masking thresholds per critical band from a psychoacoustic model; **several different amplitude envelopes** made for that stretch; each applied to give a limited version; the distortion of each (limited minus original) measured per critical band and compared with the thresholds to give a score; **one of the limited versions chosen by its score** | No, and it must stay no. See the rules below |
| US 9,350,312 (iZotope, 2013) | A gain envelope made by matching a histogram of the recording's level over time to a target histogram | No |
| US 12,457,449 (GN Audio, in force) | See the third screen: a regression or classifier that turns features of the input into a clipping threshold | No. The clip level stays fixed; the masking model only says how much distortion a band may keep |
| US 8,577,047 (NXP, 2010) | A loudspeaker limiter steered by a quality measure together with a prediction of cone excursion | No. No loudspeaker model |
| US 12,159,644 (Dolby, 2019) | A multiband limiter whose timbre-preserving mode is set from the listener's volume setting and a noise-compensation signal | No |
| US 10,991,377 (Goodix, 2019) | Boosting far-end speech in bands that near-end noise from a microphone masks | No |
| US 2010/0215193 (Conexant) and US 2009/0192793 (Smith), applications | An equaliser that ducks a loudspeaker's weak band; speech clipping with a measured average level | No |
| US 10,003,422 (Hahn), from the first screen | Lowering difference-signal spectral lines that are larger than the matching sum-signal lines, in overlapping transformed blocks | No, but note it now that a block transform is planned: the transform is used on the clipper's distortion only, and no difference-signal line is ever compared with a sum-signal line |

### What the planned clipper rests on

| Part | Basis | Status |
|---|---|---|
| Judging, in critical bands, whether a clipper's distortion is masked by the programme | US 4,208,548 and US 4,241,266 (Orban, filed 1977 and 1979) | Expired |
| Taking the clipped-off part as a signal of its own (output minus input), filtering it and putting it back | US 4,208,548; US 5,168,526 (Orban, filed 1990) | Expired |
| Clipping again after the filtering has let peaks grow back, several passes | J. Armstrong, Electronics Letters, 2002 | Published |
| Working out a masking threshold per band from a short-time spectrum | J. Johnston, IEEE J. Sel. Areas Commun., 1988; ISO/IEC 11172-3 (MPEG-1 audio), psychoacoustic model 1, 1993 | Published; the MPEG-1 patents have expired |
| Clipping with the distortion weighted by a masking model | Defraene and others, ICASSP 2011 and IEEE Trans. ASLP 2012 (they solve an optimisation per frame, which is not planned here) | Published, less than 20 years old; no patent by these authors on it was found |

Joining these (the filter on the clipped-off part becomes one gain per
critical band, set from the masking threshold) is our own design. It is the
1977 idea with the single drive control replaced by a control per band.

### Design, as planned

1. A new FM clipper mode, off by default. The present clipper stays as it is.
2. Per pass: clip; take the clipped-off part; in overlapping blocks, measure
   it per critical band; work out from the pass's input what each band
   masks, as it will be heard after the receiver's de-emphasis; turn down
   the clipped-off part in each band where it is above that; add it back.
   One fixed rule, one result. (As built: 512-sample blocks at 48 kHz, three
   passes, and all of the clipped-off part in a band is turned down
   together.)
3. Putting distortion back lets peaks grow, so the next pass clips again;
   the existing overshoot passes hold the ceiling at the end.
4. What cannot be hidden shows in the existing audible-distortion reading,
   and the existing adaptive drive (third screen) backs off as it does now.
5. Cost: more processor time and some tens of milliseconds more delay on
   the FM path. Tested by the audible-distortion reading at equal loudness
   against the present clipper, then by ear.

### Rules for the hearing-model clipper

- One path, one result. Never make two or more versions of the same stretch
  of audio (different drives, envelopes, band gains or pass counts) and pick
  one by a distortion score. That is US 9,225,310. The band gains come
  straight from the threshold by a fixed rule, and the adaptive drive stays
  a slow feedback from audio already sent, never a trial on audio not yet
  sent.
- The clip level is not predicted from features of the input
  (US 12,457,449).
- No comparison of difference-signal spectral lines with sum-signal lines
  (US 10,003,422).
- This is open-source software given away, not sold; a patent can still be
  infringed by making and using. If a claim is ever raised against this
  mode, it can be switched off without touching the rest.

## Clock correction on inputs and outputs

Added 21 December 2026 with drift correction for AES67 and Livewire inputs,
sound-card inputs, the sound-card outputs that do not set the pace,
web-stream inputs and the low-delay microphone path (network outputs have
had the same since 0.2). The code is `app/drift.h`. No patent search was run for
this; it rests on old published practice:

- A sample-rate converter between two unrelated clocks, steered by how full
  the queue between them is: R. Adams and T. Kwan, "Theory and VLSI
  Architectures for Asynchronous Sample-Rate Converters", *Journal of the
  Audio Engineering Society*, vol. 41, no. 7/8, 1993, and the converter
  chips built on it at the time.
- The interpolator is a windowed sinc from a table (Kaiser window), as in
  J. O. Smith and P. Gossett, "A flexible sampling-rate conversion method",
  ICASSP 1984.
- The steering is a plain proportional-plus-integral loop on the averaged
  queue level.

What it does not do, on purpose: it does not read timestamps to estimate the
sender's rate, does not stretch or shorten audio by cutting or repeating
pieces of the waveform, and does not look at the audio at all. If any of
those is wanted later, search first.

## Licence

Chosen 7 December 2026: GPL version 3 or later (`LICENSE`). What is shipped
and what each allows:

| Part | Licence | Effect on our choice |
|---|---|---|
| miniaudio 0.11.22 | Public domain or MIT-0 | None |
| Inter font | SIL OFL 1.1 | None. Keep its licence text beside the font |
| ffmpeg 9.1 with LAME 4.0 and Opus 1.6.1 (run as a separate program, not linked) | LGPL 2.1 or later; LAME is LGPL, Opus is BSD. Our own audio-only build | None on AirProc's own licence. The package carries their licences, where the source is and the build script |

Why GPL version 3 or later:

- Anyone who ships a changed AirProc, in software or in a box, has to
  publish the changes.
- It has a patent clause: contributors license any patents their
  contribution needs.
- It can take in MIT, BSD, Apache-2.0 and LGPL code later.

What follows from it:

- Every binary package carries `LICENSE` and says where the source is.
- Code under a GPL-incompatible licence cannot be added.
- Contributions come in under the same licence.
