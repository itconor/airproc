# Lining up an FM transmitter

The cheapest good way onto FM is the composite (MPX) output from a 192 kHz
sound card into the MPX input of the exciter. AirProc then makes the pilot,
the stereo signal and RDS, and its clipper decides the peak deviation. For
that to be true the exciter has to be set so that AirProc's 100 % is 75 kHz
of deviation. This page is how to set it, with or without a modulation
monitor.

The test tones are on the **Station** page. A tone replaces the programme on
every output of the station, shows a red bar on the page, and switches
itself off after ten minutes. A restart always comes back on programme.

This procedure has been worked out and the tones measured at the output of
the program. It has not yet been run by the project on a transmitter with a
modulation monitor beside it. Check the result against a monitor if you can
borrow one.

## Before you start

- Transmit only with a licence, and line up into a dummy load, not an
  aerial.
- The sound card must run at 192 kHz, and its output must reach 60 kHz or
  so (the RDS signal is at 57 kHz). Most 192 kHz cards do. None has been
  tested by the project yet; reports are welcome.
- Set the sound card's output level in the operating system to a fixed
  value (full is usual) and leave it there. Switch off any "enhancements".
  If the level control moves later, the deviation moves with it.
- In the exciter, switch off pre-emphasis, stereo coding, limiting and any
  audio processing on the MPX input. AirProc has done all of it.
- In AirProc, add an output of the signal *FM composite (MPX, 192 kHz)* on
  that sound card (Overview, Change set-up, or the set-up guide).

## With a modulation monitor

1. Choose **FM: 400 Hz at 100 % modulation, no pilot**.
2. Turn the exciter's MPX input gain until the monitor reads 75 kHz peak
   deviation.
3. Choose **FM: pilot only**. The monitor should read 9 % of 75 kHz, which
   is 6.75 kHz (or whatever pilot level is set on the FM page).
4. Choose **Off**.

## Without one: the carrier-null method

A frequency-modulated carrier disappears completely at certain exact ratios
of deviation to tone frequency. The first time is at a ratio of 2.405. A
tone of 31 187.3 Hz therefore makes the carrier vanish at exactly 75 kHz of
deviation, and that needs no calibrated instrument to see: any receiver that
shows a narrow spectrum will do, including a USB TV-stick receiver (RTL-SDR)
and free software.

1. Turn the exciter's MPX input gain right down.
2. Choose **FM: carrier-null tone (31.19 kHz at 100 %)**.
3. Watch the carrier on the spectrum display, zoomed in to a few kilohertz
   around the centre frequency. Lines 31 kHz either side are the tone and
   are expected; watch the middle one.
4. Raise the input gain slowly from zero. The carrier falls, and at one
   point drops into the noise. Stop there. That is 75 kHz.
5. It must be the **first** time the carrier disappears while coming up from
   zero. It disappears again at higher gains (at 172 kHz, then 270 kHz),
   which would be far over the limit.
6. Choose **Off**.

## Afterwards

- With the composite clipper on (FM page, Stereo encoder), programme peaks
  stay at 100 %. The filters in a sound card and an exciter can add a few
  percent on top. If your licence is strict about 75 kHz, set the exciter a
  little under the null (half a decibel is about 4 kHz) or check programme
  peaks on a monitor.
- Where the multiplex power is limited as well (ITU-R BS.412, in much of
  Europe but not in the UK), switch on *Limit multiplex power* on the FM
  page.
- Write down the exciter setting and the sound card level.

## An exciter with left and right inputs only

Use the output signal *FM audio*, and **1 kHz at -18 dBFS** on both channels
(then left only, to check the channels are the right way round). This
output is what a receiver would hear, so the exciter applies its own
pre-emphasis, and its own limiter sets the deviation: follow the exciter's
manual for the level it wants. The result will be quieter and less
controlled than composite, because the exciter's limiter works after
AirProc's clipper instead of in place of it.
