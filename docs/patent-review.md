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
- Distortion masking by a hearing model is not in AirProc. That is where
  current commercial clippers do their newer work; search again before
  building any of it.
- Never look at another processor's code, binaries or presets.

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
