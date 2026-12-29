# PocketBrut for the M-VAVE FM-1

![PocketBrut: the drums, the bass, the keys and the lead](docs/pocketbrut.png)

PocketBrut turns the M-VAVE FM-1 into a small French electro groovebox: heavy drums, a pulsing synthwave bass, big
chords and a lead, all playing at once. Pick a sound, press REC, play.

> **Beta.** It runs on a real FM-1. A very full pattern with many effects can still crackle: the mixer
> shows AUDIO LOAD, PEAK and CUTS. Installing it is at your own risk.

## What's inside

| Part | What it does |
|---|---|
| **909** | 11 drum voices with an 808-style kick and a drive per sound; 9 kits, each with its own snare and hats (TYPE mixes them) |
| **BASS** | A synthwave bass: hold a note and it pulses in time (8ths, 16ths, octaves, gallop, five acid lines...), growling 808s, with a sub, drive and glitch |
| **KEYS** | One key plays a whole chord: pads, an orchestra, brass, dirty saws, wide open chords |
| **LEAD** | A synth lead with an arpeggiator, a glide and a late vibrato for singing, lap-steel-like lines; hoover and rave sounds |

- BUILD, live: hold HOME and turn KNOB 2 up (high-pass, noise, snare roll), then let HOME go: the drop lands on the next bar, counted down on the screen. KNOB 3, a flick: STUTTER, two bars that make themselves (the beat struck again, shorter and shorter, under a riser), then the drop
- Sounds to play with the knobs: A POS and B POS (or RISE and FALL) sit on the first page, beside CUTOFF
- An ACID page on the acid lines: SQUELCH, ACCENT, SLIDE, FOLD
- Delay, reverb, phaser, grain, crush and EQ; an LFO; pump and a multiband OTT on the master
- 77 presets, a mixer, live recording with a count-in, overdub, undo note by note, takes of 1 to 16 bars
- The keys light up to help you play: the notes you used, the next one to play, or the other parts' notes
- Four looks: Hardware, Darksynth, Chrome, Amber

| | | |
|---|---|---|
| ![Drums](docs/screen-drums.png) | ![Bass](docs/screen-bass.png) | ![Keys](docs/screen-keys.png) |
| ![Lead](docs/screen-lead.png) | ![Mixer](docs/screen-mixer.png) | ![Effects](docs/screen-effects.png) |

## Install

From this repository's Releases page, download `PocketBrut-Installer-0.9.29.html`, open it in Chrome or Edge on a computer,
plug the FM-1 in over USB and click Install. The `.fwsc` file is for other updaters, such as
[The Firmware Hub](https://thefirmwarehub.com).
Save your work first. PocketBrut does not open projects made with X0X.

The [cheat sheet](docs/cheatsheet.pdf) (3 pages, also [in French](docs/antiseche.pdf)) lists the main gestures.

**Go back:** install the official M-VAVE V15 file, or any other FM-1 firmware, the same way.

## Sounds

Everything is synthesised, except a few real hats and snares (CC0, from VCSL and Virtuosity Drums, see
`assets/drums/README.txt`) and the 909's hi-hat, ride and crash: short samples from
[ER-99](https://github.com/matthewcieplak/er-99) (Matthew Cieplak) via
[9W9](https://github.com/athousanddetails/schwung-9W9), GPL-3.0.

## Credits

PocketBrut is made by HOTC. It is a fork of [X0X](https://github.com/charlesvestal/fm1-x0x) by Charles Vestal, itself a fork of
[Felucca](https://github.com/hugelton/Felucca) by Leo Kuroshita (Hügelton Instruments). The drums come from
9W9 and 8W8 by way of X0X. Every origin is in
[LICENSING.md](LICENSING.md). Thank you all.

PocketBrut was developed with the help of AI coding tools.

It is not affiliated with M-VAVE, Roland, or the authors above.

## Build

See [BUILDING.md](BUILDING.md). In short: `bash build.sh --release 0.9.29`.

## Licence

[GPL-3.0-only](LICENSE)
