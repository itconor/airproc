# Microphones

A second processor for voices runs beside the programme chains: four
microphones, each with its own chain, input and outputs. It takes no part in
the silence switch-over. Everything is on the **Microphones** tab.

The chain itself delays a microphone by 3.5 ms, whatever is switched on. How
late the voice actually comes out depends on how it gets in and out: see
[Delay, and presenters who hear themselves](#delay-and-presenters-who-hear-themselves).

![Microphones tab](images/microphones.jpg)

## Each microphone

In this order:

| Block | What it does |
|---|---|
| Input | gain, polarity, high-pass filter (fourth order, 20 to 300 Hz) |
| De-esser | finds each "s" by itself and follows where it sits; you set the most it may take off and the width (Q) of the cut |
| Gate | three bands; each is Master (opens the gate for itself and the Slave bands), Slave, Alone or Off. Looks 2 ms ahead so the start of a word is not cut |
| EQ 1 | four bands, each a bell, low shelf or high shelf |
| Leveller | slowly brings every voice to one level, and holds in the gaps |
| Compressor | three bands: threshold, ratio, attack, release and gain for each. Below a set level (*Hold the gain below*) the gain is held, so pauses and breaths are not pulled up |
| EQ 2 | four bands, as EQ 1 |
| Limiter | look-ahead brick wall, then output gain |

Each microphone also has **On**, **Bypass** (straight through with the same
delay, for comparing), **Hear before** and **Hear after**, two compare
memories (A and B) and undo. The strip of meters shows the input, the gate,
the de-esser, the compressor, the limiter and the output.

## Between the microphones

- **Lead voice.** A microphone marked Lead turns the others down while it
  speaks, each by its own amount (set on each guest microphone).
- **Mix.** The microphones marked *In the mix* are added into one signal
  with its own limiter, so it cannot overload. With sharing on, the gain goes
  to whoever is talking, so four open microphones are no noisier than one
  (gain sharing, D. Dugan, 1975).

## Inputs and outputs

A microphone's input is any input AirProc can open (sound card, AES67,
Livewire, web stream, looped file), one channel of it:

    airproc --mic1 "R;device:Desk" --mic2 "L;livewire:2001"

or under Inputs and outputs on the tab. Outputs use the signal names `mic1`
to `mic4` and `micmix` with the usual destinations:

    airproc --output mic1:livewire:2101 --output micmix:device:Desk

## Delay, and presenters who hear themselves

A presenter who hears their own voice late hears it hollow from about 10 ms
and as an echo from about 30 ms. The chain's own 3.5 ms is fine. The buffers
around it are not: run the ordinary way, with everything else in 10 ms
blocks, a microphone comes out of a sound card roughly a tenth of a second
after it went in (worked out from the buffer sizes, not measured), and out of
a network output later still (the network output buffer, 150 ms unless
changed, 20 ms at least).

**Low delay** (under *Inputs and outputs* on the tab, or `--mic-fast 96`)
runs the chain inside the sound card's own thread instead. The first
microphone that is on a sound card input, and the first sound card output
that carries a microphone or the mix, are opened together as one device with
a small buffer; what comes in is processed and handed straight back, with
nothing queued in between.

- The delay is then the chain plus the card's input and output buffers plus
  its converters. With 2 ms buffers that is about 7.5 ms before the
  converters; the tab shows the buffers the card actually gave.
- **Live: no look-ahead** (under *Between the microphones*) takes the
  chain's 3.5 ms down to one sample. The gate then opens as the word
  arrives, not 2 ms before it, and the limiter catches a peak on the
  sample itself, so a hard peak is clipped more squarely. The mix has a
  limiter of its own: 1.5 ms more, or one sample when live.
- Use the same interface for the input and the output. Two different cards
  work but run on two clocks, and the audio library keeps a buffer between
  them.
- Set the card to 48 kHz. At another rate it is resampled, which adds delay.
- Start at 2 ms. Clicks mean the computer cannot keep up at that size: go up
  a step. A small computer that is also running the three programme chains
  may need 5 ms.
- Only that one output is low-delay. Other microphone outputs, the meters
  and Listen get the same audio the ordinary way, late. Microphones that are
  not on that card (another card, AES67, Livewire) still take part in the mix
  and the ducking, and are late by their own buffers.
- If it cannot run (no microphone on a sound card, no microphone output on
  one, or the card refuses), the tab says why and the microphones run the
  ordinary way.

What has and has not been tested: the path was run with no sound hardware
(buffers of 96 frames each way granted, audio flowing, nothing dropped), and
the self-test checks that a click handed in comes back in the same call,
late by the chain's delay and nothing else. It has **not** been run on a real
interface, so the delay has not been measured with a loop-back and how small
a buffer each system allows is not known. Expect macOS (Core Audio) and Linux
(ALSA, JACK) to do well; on Windows it depends on the driver, and there is no
ASIO support.

Over the network there is no low-delay path: a microphone that arrives or
leaves by AES67 or Livewire is late by the receive and output buffers. For a
presenter's own headphones, use a sound card, or monitor the microphone dry
from the desk.

## Voice presets and sessions

A **voice preset** is the sound of one person (everything in the table above
except the desk set-up) and can be loaded on any microphone. Eight are built
in: *Natural*, *Flat (filter and limiter only)*, *Warm and close*, *Bright
and clear*, *Loud and dense*, *Phone or remote guest*, *Deep and punchy* and
*Presenter with a light gate*. Voice presets export and import as small text
files.

A **session** is all four microphones as they stand: who is on each, their
sound, who leads and the mix. A playout system can recall one at a programme
change:

    POST /api/mic/session/load?name=Breakfast

## Not built

Sharing presets between processors automatically (export and import do it by
hand), and linking the lead voice across two processors. Preset files from
other makers' voice processors cannot be read.
