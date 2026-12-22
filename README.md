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
| `config/midi.cfg` | written by the plugin: `[creator5_midi]` with folder and default volume, and the macros |
| `config/my-printer.cfg` | gets `[include midi.cfg]` at the end; created if missing |
| `config/printer.cfg` | gets `[include my-printer.cfg]` before the SAVE_CONFIG block, only if missing |
| `/usr/data/opencreator/oc-midi-data/` | settings |

Changed files are backed up first (`*.bak-oc-midi`). Uninstalling removes the include and `midi.cfg`; MIDI files and
settings stay. Klipper sees new or changed macros after a restart (button on the page, refused during a print).

The buzzer does not play during a print, and in tunneled mode it can't be used.

## Tests (on a PC)

    gcc -O1 -o test/md src/oc_midi.c -lm && python3 test/run_tests.py /path/to/kalico test/md

`tools/make_midis.py` builds the included files. License: GPLv3.
