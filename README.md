# OpenCreator MIDI (oc-midi)

A web page for the MIDI player of the **Flashforge Creator 5 / 5 Pro** buzzer. The sound is made by OpenCreator's own
`[creator5_midi]` module (thanks to its authors); this plugin manages the files and the macros. Native C daemon, port
**8795**, Italian / English. No extra packages.

> **Disclaimer**
>
> This plugin is provided "as is", without warranty of any kind, express or implied. Whoever installs or uses it does so entirely at
> their own risk and under their own full responsibility. To the maximum extent permitted by law, the author accepts no
> liability of any kind for any damage, loss or injury, direct or indirect, to the printer, to prints, to property, to data or
> to people, arising from installing it, using it or not being able to use it. By installing it you accept these terms.

- play and stop, with volume, speed, transposition and channel for each file
- listen on the PC first
- import, export, rename and delete MIDI files (format 0 and 1)
- give a file its own Klipper macro, to use from Mainsail, G-code or other macros
- let a file play by itself: print finished, print cancelled, print error, Klipper start
- 12 files included: 8 Christmas and classic tunes, all traditional or public domain, and 4 short signals

## Printer or SBC?

| Where | Plugin |
|---|---|
| **Creator 5** (this one, native C) | `oc-plugin install https://github.com/pappicio/oc-midi` |
| **SBC** (Python, nothing stays in memory on the printer) | `oc-plugin install https://github.com/pappicio/oc-tunneled-midi` |

Only one of the two is installed. If an SBC is found this installer asks where, and with 256 MB of memory it proposes the SBC. Both work
in SoC and in tunneled mode. To move it there: install the other one on the SBC (it copies songs, macros and settings, then stops),
`oc-plugin remove oc-midi` here, and install the other one again.

## Build and install

    make clean && make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-
    oc-plugin install https://github.com/pappicio/oc-midi

The binary goes to `bin/oc-midi` and must be there before installing.

## Files

| Path | What |
|---|---|
| `config/midi/` | the MIDI files; the included ones are copied there once each |
| `config/api-server/oc-midi.cfg` | written by the plugin: `[creator5_midi]` with folder and default volume, and the macros (`MIDI_STOP` stops the music) |
| `/usr/data/opencreator/oc-midi-data/` | settings |

The API Server (1.29.0 or later) loads that folder. Until 1.3.0 the macros were in `config/midi.cfg`, included from
`my-printer.cfg`: the update moves them, after a backup (`*.bak-oc-midi`). With an older API Server they stay there.
Uninstalling removes the file; MIDI files and
settings stay. Klipper sees new or changed macros after a restart (button on the page, refused during a print).

The buzzer does not play during a print.

## Tips for the sound

A buzzer has no low tones and every voice takes volume from the others. The included songs are a loud melody with a very
light accompaniment. **Clean for the buzzer** (in the Macro panel) makes such a copy of any imported file: only its
melody, without drums, in a good octave.

## On the touchscreen

With [HappyScreen](https://opencreatorcfw.github.io/happyscreen/) 0.8.0 or newer the touchscreen can have a **MIDI** page. Turn on
**Add to HappyScreen** in the web page and tick the songs you want there; it is saved at once. It is off until you want it. On the
screen: **Settings**, **HappyPlugins**, or hold a widget on the home screen and add **MIDI**.

- One button for each ticked song (39 at the most), and **Stop** while one plays. Never during a print.
- It works in SoC and in tunneled mode. The page talks with this plugin through Moonraker, and only while it is open. The API Server
  (1.26.0 or newer) puts it there and takes it away.

## Tunneled mode

The songs stay on the printer and this daemon plays them itself, with the mixer of OpenCreator's `c5_buzzer.c` (GPLv3,
thanks to its authors), because Klipper runs on the SBC. The installer asks for the SBC (it proposes
`opencreatorsbc.local`) and connects once with SSH; the password is not stored. It writes `config/mode-monitor/oc-midi.cfg` there,
that the Mode Monitor (2.13.0 or later) loads; the macros ask the printer to play with `curl`. From then on every change made on the page, in
SoC or tunneled mode, is written to both, through the SBC's Moonraker; if the SBC is off, the plugin tries again every
minute. Klipper reads new macros when it starts. An SBC can also be linked later, from the page in tunneled mode.
Uninstalling takes the macros away from the SBC too. A song stops if a print starts.

## Tests (on a PC)

    gcc -O1 -pthread -o test/md src/*.c -lm && python3 test/run_tests.py /path/to/kalico test/md
    python3 test/test_install.py test/md
    python3 test/test_happyscreen.py test/md

`tools/make_midis.py` builds the included files. License: GPLv3.

## What it installs or checks

The OpenCreator plugins work together, so installing or updating any of them checks that these are present on both
machines, and installs the missing ones:

| Machine | Plugin | What it is for |
|---|---|---|
| Creator 5 (SoC) | [api-server](https://github.com/pappicio/api-server) | dashboard of the Creator, SoC / tunneled switch, sync with the SBC |
| SBC | [oc-plugin manager for SBC](https://github.com/pappicio/oc-plugin-manager-for-SBC-) | `oc-plugin` on the SBC: installs and starts its plugins |
| SBC | [oc-tunneled-mode-monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) | dashboard of the SBC, SoC / tunneled switch, sync with the Creator |

The two machines find each other with OpenCreator's own link ([oc-plugin link](https://opencreatorcfw.github.io/cfw/rpi-klipper/link/)): mDNS is not needed any more. The plugins opencreator-mdns and oc-tunneled-mdns are removed when all the plugins on both machines are up to date.

For itself, this plugin also installs or checks:

- its Klipper config, `oc-midi.cfg`, on the Creator and on the SBC (there over SSH)
- if you turn it on, its page on the touchscreen (removed with the plugin)

- **At install** it asks if an SBC is connected. If yes, it asks IP address (suggested when the two are linked), user `[pi]`,
  SSH port `[22]` and password. Without an SBC, only the Creator side is installed.
- What is already there is updated only when its repository has a newer version; its settings stay. The password goes to `ssh` only and is not stored.
- **An update** asks for the other machine only if something is missing there or too old.
- If the other machine is off or the password is wrong, this plugin is installed all the same.
- During a print nothing of this is installed. To run the check later, from the plugin folder: `sh scripts/oc-peer.sh`
- **Uninstalling** removes only this plugin, never the ones in the table.
