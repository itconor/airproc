# Small computers

What AirProc needs depends almost entirely on whether it is processing for
FM. The FM chain works at 192 kHz with an oversampled clipper and takes
several times the processor time of the DAB and streaming chains together.
A chain that feeds nothing can be switched off (Overview, *Switch off* on
the chain; the set-up guide does it for you), and then costs nothing.

## Measured on a Raspberry Pi 4 (11 December 2026)

Raspberry Pi 4 Model B, 1 GB, 64-bit Raspberry Pi OS, built from source with
`-O3`, the Hit Music preset, a file as input and no sound card (so the
sound card's own load is not in these figures). The program does all its
processing on one core, so the figures are a share of one core.

| Chains running | Share of one core | Dropouts |
|---|---|---|
| Streaming only | 17 % | none |
| DAB and streaming | 18 % | none |
| FM only | 87 % | none in the 25 seconds watched; too close to rely on |
| FM, DAB and streaming | over 100 % | yes, continuously |

So a Pi 4 is a comfortable online or DAB processor and is not enough for FM.
A Raspberry Pi 5 is two to three times as fast per core and should carry FM;
that has not been measured yet. The microphone processor was not running in
these tests.

Memory is not a concern: the program used about 60 MB.

Building on the Pi itself took about fifteen minutes one file at a time
(1 GB is too little to compile several files at once).
