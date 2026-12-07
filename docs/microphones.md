# Microphones

A second processor for voices runs beside the programme chains: four
microphones, each with its own chain, input and outputs. It takes no part in
the silence switch-over. Every microphone is delayed by 3.5 ms, whatever is
switched on. Everything is on the **Microphones** tab.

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
