# Processing

## The signal chain

    48 kHz in -> input tools (per input) -> declipper (optional) -> high-pass -> phase rotator
              -> expander (optional) -> gated AGC -> presenter monitor output
      each chain then starts with stereo width, mono bass and bass enhancement (all optional)
      +-> FM:        5-band crossover -> per band slow AGC -> compressor -> limiter -> sum
      |              -> equaliser (optional) -> multiplex power limit (optional)
      |              -> bass clipper (optional) -> x4 to 192 kHz with 15 kHz low-pass
      |              -> HF limiter (optional) -> pre-emphasis -> final clipper
      |              -> stereo encoder -> composite clipper -> + pilot + RDS -> MPX
      +-> DAB:       its own 5-band stage -> equaliser, codec filters (optional) -> drive
      |              -> loudness hold (optional) -> true-peak look-ahead limiter -> DAB output
      +-> Streaming: its own 5-band stage -> equaliser, codec filters (optional) -> drive
                     -> loudness hold (optional) -> true-peak look-ahead limiter -> streaming output

FM, DAB and streaming share the high-pass, the phase rotator, the AGC and the
multiband AGC settings (the **Input & AGC** tab). Each has its own crossover
frequencies, compressors, limiters and band mix on its own tab, under the
setting keys `fm.`, `dab.` and `stream.` (`dab.band.2.comp.ratio`,
`stream.xover.1`). A key without a chain name (`band.2.comp.ratio`) is the
older form and sets all three, so older presets still load. *Copy these band
and equaliser settings to …* on each chain's page copies a chain's five bands
and its equaliser to another.

![Streaming chain](images/streaming.jpg)

## The stages

- **Input tools**: per input, before anything else hears it: trim (±24 dB),
  balance, channels (stereo, swapped, left on both, right on both, mono) and
  polarity of either channel. They belong to the input, not to the preset:
  set them on the **Input & AGC** tab, and they change without a break in the
  audio. The silence switch and the input meters see the input after them.
- **Declipper** (`declip.enabled`): puts back the peaks of music that was
  clipped in mastering, before anything else works on it. It looks at each
  half-wave: a natural peak is rounded, a clipped one has a flat top. When
  at least eight flat tops in three seconds agree on a level, and that level
  is the highest the programme reaches, every sample from 96 % of that level
  up is treated as unknown and rebuilt from the audio either side (Janssen,
  Veldhuis and Vries 1986), never lower than it arrived (Abel and Smith
  1991). Audio with no flat tops passes through sample for sample. Off by
  default. It adds 21 ms of delay to every output **and to the presenter
  monitor**, so do not use it where presenters listen to the monitor output.
  Measured, not listened to: on six tracks clipped on purpose so that 0.5, 2
  and 5 % of samples were flat, the result is on average 2.9 dB closer to
  the unclipped original (0 to 6 dB by track; nothing got worse), 1.8 dB
  after a 128 kbit/s MP3, and after the whole Hit Music chain 2 to 5 dB
  closer to what the chain makes of the unclipped original. It does nothing
  for a master that was made loud with a limiter and not clipped, which is
  most of them: of 30 chart tracks tried as 128 kbit/s MP3 it found clipping
  in one. Cost: under 1 % of one core per channel on the development machine
  while it is rebuilding, next to nothing when it is not.
- **High-pass**: removes rumble and DC below the set frequency.
- **Phase rotator** (`rotator.`): all-pass filters that even out lopsided
  waveforms, mostly voices, so the limiters and clippers have less to do.
  Levels and tone are unchanged.
- **Expander** (`expander.`): turns down what is under `expander.threshold`
  (a level at the input) by `expander.ratio`, never by more than
  `expander.range` dB, so the noise of a phone line or an outside-broadcast
  feed is not carried up in the pauses by the AGC and the compressors. It
  opens in 3 ms and closes at `expander.release`. Off by default; clean
  sources do not need it.
- **AGC**: a slow wideband gain that brings every source to the same level.
  It holds its gain in pauses (the gate), so silence is not pulled up.
- **Stereo** (`fm.stereo.width`, `fm.stereo.monoBass`, and the same for
  `dab.` and `stream.`): at the start of each chain. Width is how much of
  the difference between left and right goes through: 100 % as it comes, 0
  mono, up to 200. Mono bass makes the channels the same below a frequency.
  Both are fixed settings on the whole difference signal. Wider stereo is
  more work for the clipper or limiter that follows, and on FM more
  multipath distortion on a weak signal. The Detail meter shows the
  left/right correlation of each output (+1 mono, 0 unrelated, below 0 will
  cancel in mono) and how far the difference is under the sum.
  The two shipped presets set width 120 % and mono bass below 120 Hz on all
  three chains.
- **Bass enhancement** (`fm.bassEnh.`, `dab.bassEnh.`, `stream.bassEnh.`):
  adds the second and third harmonic of the bass below `bassEnh.freq`, so a
  small loudspeaker that cannot play a low note still gives it. The bass is
  split into three bands half an octave wide and each makes its harmonics by
  itself; one note gives exactly its octave and the harmonic above, at
  `bassEnh.amount` dB against the note (the third 6 dB lower). The bass
  itself is unchanged. Off by default and in the shipped presets. Two bass
  notes sounding at once also give a tone at the sum of their frequencies,
  about as loud as a harmonic; any enhancer of this kind does that. At -18
  on a two-minute music clip with the Christmas preset the output differed
  from the output without it by 32 dB under the programme, nearly all of it
  between 90 and 300 Hz (measured, not listened to). The first version
  shaped the whole bass at once and was heard on air as distortion; this
  one replaced it on 11 December 2026.
- **Multiband AGC** (`mbagc.`): after the crossover each band is steered
  slowly (seconds) towards a level of its own, so a dull record and a bright
  one reach the compressors with about the same balance. A band may move
  `mbagc.range` dB and sit no further than `mbagc.coupling` dB from the
  average of the five; a band that is nearly empty is left where it is.
- **Five-band compressor and limiter**: per band threshold, ratio, attack,
  release, limiter and output level.
- **Equaliser** (`fm.eq.`, `dab.eq.`, `stream.eq.`): a low shelf, two bells
  and a high shelf for each chain, after its five bands have been summed. An
  equaliser before the bands would be evened out again by the multiband AGC,
  which steers every band to its own level; here what is set is what goes to
  air. It comes before the clipper or limiter, so a boost makes those work
  harder. Off by default.
- **Codec filters** (`dab.codec.`, `stream.codec.`): a steep low-pass
  (`codec.lowpass`) and the stereo difference rolled off above
  `codec.sideLowpass`, for outputs that go to a codec at a low bit rate,
  which otherwise spends bits on the top octave and on stereo up there. To
  start from: 128 kbps MP3 or 64 kbps AAC, low-pass 15000; 96 kbps MP3 or
  48 kbps AAC, low-pass 13000 and the difference from 8000. Off by default;
  leave it off at 192 kbps and above.
- **Loudness**: the meters read programme loudness (ITU-R BS.1770) and true
  peak for every output. `stream.loudness=1` with `stream.target=-16` (and
  the same for `dab.`) slowly trims that output to hold the target, within
  `stream.loudnessRange` dB. With `out.truePeak` on (the default) the DAB and
  streaming limiters hold their ceilings in dBTP, not just sample peak.
- **FM**: pre-emphasis (50 or 75 µs), a distortion-cancelled final clipper,
  the stereo encoder, a composite clipper that protects the pilot, and RDS.
- **Hearing-model clipper** (`fm.mask`, `fm.maskMargin`, `fm.maskPasses`;
  off by default): the final clipper takes what it clipped off as a signal
  of its own and, in 11 ms blocks, compares it band by band with what the
  programme masks as a receiver plays it. Where it would be heard it is
  turned down to `fm.maskMargin` dB against the masking threshold; where the
  music covers it, it stays. That lets peaks grow back, so it is done
  `fm.maskPasses` times and the overshoot passes hold the ceiling at the
  end. Measured on a two-minute reel of eight songs with the Hit Music
  preset and the adaptive drive off (measured, not listened to): at the same
  drive the share of frames with audible clipper distortion fell from 17.9 %
  to 2.7 % (drive 6) and from 51.1 % to 15.4 % (drive 8), for 0.2 to 0.3 dB
  less loudness; at the same distortion reading it is 1.1 to 1.4 dB louder.
  With the adaptive drive on it came out 0.6 dB louder and the drive sat at
  the top of its range, so raise `fm.adaptBoost` to use the rest. Cost: FM
  output 35 ms later with three passes, about a tenth more processor time,
  and MPX overshoots about 0.7 % higher (103.7 % against 103.0 % at drive
  8); one or two more overshoot passes bring that back. Switching it on or
  off rebuilds the clipper and clicks. Not yet tried on a transmitter.
- **Adaptive drive** (`fm.adapt`, `fm.adaptTarget`, `fm.adaptBoost`,
  `fm.adaptCut`): every 21 ms the distortion the final clipper added is
  compared, critical band by critical band, with what the programme masks.
  When it is audible in more than `fm.adaptTarget` % of the last two seconds
  the drive into the clipper comes down (up to 1 dB/s); when it has stayed
  well under for ten seconds, the drive creeps up (0.05 dB/s): back to
  `fm.drive` always, and above it only while the clipper has work to do. It stays within `fm.adaptBoost` dB above and `fm.adaptCut`
  dB below `fm.drive`. Off in blank settings; on in every shipped preset
  except Classical and Jazz, with 5 % allowed, up to 3 dB of boost and up to
  6 dB of cut. The deep cut is there because the final clipper is far more
  audible on a bare voice than on music at the same drive (a presenter
  through Hit Music: audible in 38 % of frames at fixed drive, 6 % with 3 dB
  of cut allowed, 1.9 % with 6 dB; the voice is then 2.5 dB quieter than the
  music on FM, and dense pop 0.4 dB quieter than at fixed drive). It follows
  the clipper's distortion, not what kind of programme it is: nothing here
  detects speech. The meters show the audible share and
  the drive offset whether it is on or off. On five full songs with the Hit
  Music preset and a 5 % target, the average loudness was within 0.6 LU of
  fixed drive and the worst two-second bursts of audible distortion fell from
  25 to 4 % (The Pogues) and from 41 to 14 % (The Waitresses). Measured, not
  listened to.
- **Bass clipper** (`fm.bassClip`, `fm.bassClipFreq`, `fm.bassClipLevel`):
  everything below `fm.bassClipFreq` is clipped on its own at
  `fm.bassClipLevel` dB under the final clipper's level, and what the
  clipping added is low-passed at four times that frequency. Heavy bass then
  no longer pushes what rides on it into the final clipper. Off by default.
  On the 20-minute test sequence with the Hit Music preset it made little
  difference (the final clipper's audible distortion went from 3.5 to 3.3 %
  of frames at -3 dB and 3.1 % at -6 dB, same loudness): the band limiters
  and the clipper's own bass distortion cancelling already hold the bass
  there. It is for presets that push the bass harder than that.
- **HF limiter** (`fm.hfLimit`, `fm.hfLimitAllow`, `fm.hfLimitRelease`):
  works out, 1 ms ahead, what the pre-emphasised signal will be, and when a
  bright sound would pass the final clipper's level by more than
  `fm.hfLimitAllow` dB it gives the signal less pre-emphasis for that moment.
  Only the highs come down, and never by more than the pre-emphasis put on.
  It comes on over about 5 ms, so a single sharp peak is left to the clipper,
  and while the programme stays bright it lets go only as far as a slowly
  moving level. Where a bass or voice peak is over the clipper's level by
  itself, the highs are judged against that peak, not the clipper's level.
  Off in a blank set of settings and in the shipped presets.
  As first released (0.2.0) it came on at once, let go in 15 ms and took the
  highs away under every loud bass peak, and the top end fluttered on cymbals
  and sleigh bells; a listener heard it in a car. On three minutes of
  Christmas pop recorded from a station's feed, with the clipper driven 6 dB,
  the gain above 6 kHz moved 2.0 dB rms within 0.4 s with that limiter,
  0.9 dB with none and 1.0 dB with this one at 3 dB allowed. The clipper
  touched 0.87 % of samples with none and 0.74 % with this one, and the
  comparison of output with input found the same residue either way
  (audible in 1.2 and 1.3 % of frames). So on that material it does little
  good and little harm; it is for bright speech and sustained treble into a
  hard-driven clipper. The reworked limiter is measured, not listened to.
- **Multiplex power** (`fm.bs412`, `fm.bs412Target`): holds the 60-second
  multiplex power of ITU-R BS.412 at the target (0 dBr where it is the rule)
  by turning the level into the final clipper down.
- **Speech reading**: the meters show whether the programme looks like a
  bare voice or music. It is a reading only and changes nothing in the sound;
  [patent-review.md](patent-review.md) says why.

A note on the "audible distortion" figures in this file and in the preset
headers: up to 0.2.0 the offline tools judged the output against the bare
input, and counted the phase rotator's (and the bass clipper crossover's)
phase shift as distortion near 176 Hz. They now judge against the input
after those all-pass stages. Figures quoted from before the change are too
high wherever the rotator was on: on speech the streaming output read 8.1 %
and is 0.9 %; on rock 2.8 % and 1.3 %. The figure the adaptive drive works
from was never affected.

On twelve Christmas records the song-to-song loudness spread of the
streaming output was 2.4 dB without the rotator and multiband AGC, 1.7 dB
with them and 1.1 dB with the loudness hold on. Measured, not listened to.

![Input and AGC meters](images/input-agc.jpg)

## RDS and now playing

The **Station** tab sets the RDS programme service name (PS), PI code,
programme type and radiotext. A playout system sets the now-playing text with

    GET /api/nowplaying?artist=Artist&title=Title

or `?text=…` (empty clears it), or by writing it to a file named with
`--nowplaying-file`. It replaces the radiotext and is sent to Icecast
servers.

RDS text goes out in plain letters: accents are taken off ("Beyoncé" is sent
as "Beyonce"), typographic quotes and dashes become the plain ones, and a
character with no plain form becomes "?". RDS has its own character table
and receivers differ in how much of it they show, so this is what reads
correctly everywhere. Icecast gets the text as it was sent, accents and all.

Also on the Station tab, saved with the station and not with presets:

- **Alternative frequencies** (`rds.af`): up to 25, in MHz, sent by method A.
- **RT+** (`rds.rtplus`): tags the artist and the title in a radiotext of
  the form "Artist - Title", which is what the now-playing request gives.
- **TP, TA and music/speech** (`rds.tp`, `rds.ta`, `rds.ms`). A playout
  system switches a traffic announcement with `POST /api/set` and the body
  `rds.ta=1`, then `rds.ta=0`.
- **UECP**: with a port given under *RDS data in* on the Network tab,
  AirProc listens on that UDP port for UECP frames (the protocol RDS
  management systems speak to hardware encoders) and takes PI, PS,
  radiotext, PTY, TP/TA and music/speech from them. UECP has no password,
  so frames are taken from this computer only unless the Network tab names
  the one address they come from (or `any`). Other messages are
  passed over. Tested against frames built from the specification, not yet
  against another maker's software.

RDS clock time, EON and TMC are not built.

## Timing and the presenter monitor

- **Output delay** (`delay.fm`, `delay.dab`, `delay.stream`, 0 to 10000 ms):
  holds a whole output back, so FM, DAB and streaming reach the listener
  together, or transmitters on one frequency line up. The FM delay applies
  to the composite and the FM audio alike. Saved with the station.
- **Presenter monitor** (output signal `cue`): the on-air input after the
  high-pass, rotator, expander and AGC only, into a soft ceiling. It is
  about 1 ms behind the input (22 ms with the declipper on), where the processed outputs are tens of
  milliseconds behind, so presenters can wear it without hearing an echo of
  their own voice. `cue.gain` sets its level. What the output itself adds
  still counts: a sound card adds its buffer, and a network output adds the
  network output buffer, so for this use set that buffer low or use a sound
  card.

## Presets

A preset holds the processing settings only; the station identity and the
inputs and outputs are not part of it. The preset bar at the top of every
page shows the preset in use and whether it has been changed since it was
loaded (**Save**, **Save as…**, **Revert**).

Six presets come with the program and are put in the data folder the first
time it runs (one you have changed is never overwritten):

| Preset | For | How it was made |
|---|---|---|
| Hit Music | chart and pop: dense, loud, bright | tuned on a real station's output and listened to |
| Christmas | a playlist of records from every era, for streaming | tuned on twelve records and listened to on air |
| Community Mix | a bit of everything: music of every decade and speech | worked out and measured; not tuned by ear |
| Rock | rock, indie and guitar music | worked out and measured; not tuned by ear |
| Speech and Talk | talk, news, sport, phone-ins (expander on) | worked out and measured; not tuned by ear |
| Classical and Jazz | dynamics kept; quiet on FM by design | worked out and measured; not tuned by ear |

The four that were not tuned by ear are starting points. Each file's first
lines say what it measured on two minutes of pop music.

- Presets are `key=value` text files in the data folder's `presets` folder.
  **Export** downloads one; **Import a file** loads one, with the option of
  putting it on air at once. Missing settings take their defaults.
- **Factory default** is always there.
- **Compare A / B** keeps two sets of settings to flip between.

## Presets by time of day

The **Presets** tab, under *By time of day*: each line is a time, the days it
applies to and a preset. At that time on those days the preset is loaded and
stays until the next entry or until someone loads another. It uses the
computer's local time (set `TZ` in Docker). A switch is missed if the program
is not running at that minute; it is not caught up afterwards.

## Tuning to a target

`airproc-tune` makes a preset from recordings of the station's own music:

    airproc-tune song1.wav song2.wav --loudness -16 --out mine.preset
    airproc-tune song1.wav song2.wav --reference liked.wav --chain fm --out mine.preset

It runs the offline processor again and again, each time moving one setting
(drive, compressor thresholds, ratio, make-up and release, and with a
reference the band mix) a step up or down, keeping what brings the result
closer to the loudness asked for or to the reference's loudness, density and
tonal balance, and halving the steps when nothing helps. About a second per
try. It only measures: listen to the result before putting it on air.

`airproc-offline` runs the processor on a file and reports measurements:

    airproc-offline in.wav --preset mine.preset --mpx mpx.wav --monitor monitor.wav --dab dab.wav --stream stream.wav

## Tuning assistant

**Assistant** tab. You type what you hear or what you want ("voices sound
harsh on FM", "not as loud as the others"), and a language model proposes
setting changes, each with its reason. You tick the ones you want and apply
them; *Put these back* and the page's Undo reverse them. Nothing changes
without that.

It needs a model to ask, chosen under *Set-up* on the same tab, and is off
until one is:

- **Claude**, Anthropic's service, with your own API key. The key is kept
  where the Icecast passwords are (the keychain on macOS, an encrypted file
  on Windows, an owner-only file elsewhere), never in the settings files and
  never shown again. Each question costs a little on that account. The model
  is `claude-opus-5-5` unless another is named.
- **Ollama**, a model on a computer of your own (`http://host:11434`). Free
  and private; expect weaker answers from small models.

What is sent with a question: the name, range and value of every processing
setting, the page's explanation of each control, a summary of the meters over
the last minute, what you typed, and your last three exchanges. No audio, and
not the station name, RDS, addresses or passwords. The request is made by the
`curl` program, as alerts are.

What a model may do is checked by AirProc, not left to the model: a proposal
must name a real setting, is held to that setting's range and step, and is
dropped if it touches pilot, RDS or composite levels or the multiplex power
limit, which are set to a licence and a modulation monitor. The model cannot
hear the programme; it reasons from numbers. It reads no speech/music
detector reading, and it acts only when a person asks and accepts.

Tested with a stand-in model only: the requests, the reading of answers and
the checks are covered by the self-test, and the page was driven end to end
against a fake Ollama server. It has not yet been run against Claude or a
real Ollama model, so how good the advice is has not been judged.

## Importing Stereo Tool settings

Presets tab, *Import a file*, with a `.sts` file. The importer reads the
settings file as text and maps what has a clear meaning from its name and
units: high-pass, wideband AGC times, the newer multiband compressor
(thresholds as a shape across bands, ratio, attack, release, per-band limit
and output level), pre-emphasis, stereo, pilot and RDS levels, and on request
the station name, PI code and programme type. Everything else switched on in
the file is listed as not available. A preview shows what would change before
anything does.

It is an approximation and has not been checked against Stereo Tool's sound:
the unit conversions are inferred from two public settings files and the key
names. It never switches the AGC off and it skips times too short to be real.

## Monitor

The **Monitor** tab draws one reading a second for the last hour: output
loudness, the loudness target when one is held, the input peak, the gain
taken off by the busiest band and the AGC gain. Below them, the spectrum of
the input and of the chain's output now, and for FM the multiplex to 80 kHz.
