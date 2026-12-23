# OpenCreator MIDI (oc-midi)

A web page for the MIDI player of the **Flashforge Creator 5 / 5 Pro** buzzer. The sound is made by OpenCreator's own
`[creator5_midi]` module (thanks to its authors); this plugin manages the files and the macros. Native C daemon, port
**8795**, Italian / English. No extra packages.

- play and stop, with volume, speed, transposition and channel for each file
- listen on the PC first
- import, export, rename and delete MIDI files (format 0 and 1)
- give a file its own Klipper macro, to use from Mainsail, G-code or other macros
- let a file play by itself: print finished, print cancelled, print error, Klipper start
- 12 files included: 8 Christmas and classic tunes, all traditional or public domain, and 4 short signals

## Build and install

    make clean && make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-
    oc-plugin install https://github.com/pappicio/oc-midi

The binary goes to `bin/oc-midi` and must be there before installing.

## Files

| Path | What |
|---|---|
| `config/midi/` | the MIDI files; the included ones are copied there once each |
| `config/midi.cfg` | written by the plugin: `[creator5_midi]` with folder and default volume, and the macros (`MIDI_STOP` stops the music) |
| `config/my-printer.cfg` | gets `[include midi.cfg]` at the end; created if missing |
| `config/printer.cfg` | gets `[include my-printer.cfg]` before the SAVE_CONFIG block, only if missing |
| `/usr/data/opencreator/oc-midi-data/` | settings |

Changed files are backed up first (`*.bak-oc-midi`). Uninstalling removes the include and `midi.cfg`; MIDI files and
settings stay. Klipper sees new or changed macros after a restart (button on the page, refused during a print).

The buzzer does not play during a print.

## Tips for the sound

A buzzer has no low tones and every voice takes volume from the others. The included songs are a loud melody with a very
light accompaniment. **Clean for the buzzer** (in the Macro panel) makes such a copy of any imported file: only its
melody, without drums, in a good octave.

## Tunneled mode

The songs stay on the printer and this daemon plays them itself, with the mixer of OpenCreator's `c5_buzzer.c` (GPLv3,
thanks to its authors), because Klipper runs on the SBC. The installer asks for the SBC (it proposes
`opencreatorsbc.local`) and connects once with SSH; the password is not stored. It writes `midi.cfg` there, with its include
at the end of `my-printer.cfg`; the macros ask the printer to play with `curl`. From then on every change made on the page, in
SoC or tunneled mode, is written to both, through the SBC's Moonraker; if the SBC is off, the plugin tries again every
minute. Klipper reads new macros when it starts. An SBC can also be linked later, from the page in tunneled mode.
Uninstalling takes the macros away from the SBC too. A song stops if a print starts.

## Tests (on a PC)

    gcc -O1 -o test/md src/oc_midi.c -lm && python3 test/run_tests.py /path/to/kalico test/md
    python3 test/test_install.py test/md

`tools/make_midis.py` builds the included files. License: GPLv3.
