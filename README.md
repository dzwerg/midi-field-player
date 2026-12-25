# MIDI FIELD PLAYER for OP-1 Field

**Development version 1.6.2 · Pack 19 · open-field Level 5**

Play Standard MIDI Files through the OP-1 Field synth, follow the notes on a piano roll or an 88-key keyboard, and step through chords by ear.

This guide covers the [development source](midiplayer/recipe.json). The [main branch](https://github.com/dzwerg/midi-field-player/tree/main) documents v1.3 (pack 14). The existing v1.3 Scrollfix binary uses different controls. Build this branch to use v1.6.2.

## Quick start

1. Use OP-1 Field OS 1.7.3 with a compatible Level 5 [open-field](https://github.com/LaP0573/open-field) base. Build the pack using the instructions below.
2. Copy the newly built `midiplayer.pack` to **packs** over MTP. Replace any previous copy with the same pack ID. Reload or restart as required by open-field.
3. Copy your `.mid` files into the **midiplayer** folder created by open-field over MTP.
4. Select and enable **midiplayer** as the synth sequencer. Turn blue to choose a song and press blue to play. Press yellow to stop and rewind.

## Controls

Use these shortcuts with the menu closed. The built-in HELP screen in 1.6.2 shows outdated view and zoom shortcuts. See [issue #1 for the correction and test checklist](https://github.com/dzwerg/midi-field-player/issues/1). This table follows [midiplayer_input](midiplayer/midiplayer.cpp#L724-L779).

| Encoder | Turn | Press | SHIFT + turn | SHIFT + press |
| --- | --- | --- | --- | --- |
| Blue | Select a file while stopped | Play / pause / resume | — | Stop and rewind |
| Yellow | Seek during playback or step while paused | Stop and rewind | Previous / next playlist song | Switch piano roll / keyboard |
| Gray | Speed from 50% to 200% in 5% steps | Once / loop | — | Toggle keyboard autozoom |
| Red | Transpose by up to 24 semitones either way | Open menu | — | — |

Hold **HELP** to see shortcuts while playback continues. In the menu, turn red to highlight an item and press to select it. Press an editable value, turn to adjust it, then press again to finish. Choose **BACK** or **EXIT** to return.

## Changes since v1.3

### Seek and listen one chord at a time

During playback, each yellow jog step moves five seconds. Pause with blue, then turn yellow to hear the previous or next note onset. Notes starting together form one step. The preview includes notes still held at that point and uses their remaining durations. Press blue to resume from the selected position.

### Files, velocity and playback

- **FILES** lets you browse and load songs while stopped.
- **VELOCITY** scales new notes by **MASTER**, **BY TRACK** and **BY CHANNEL**. Each multiplier runs from 0% to 200% in 5% steps. The channel list shows channels containing notes. Loading a song resets all three levels to 100%.
- **PLAYBACK** groups loop, speed and transposition. Loop repeats the current song during single-file playback or the whole list during playlist playback.

### Display

- **ROLL TIME ZOOM** cycles through 1×, 2× and 4×. The vertical range is calculated when the song loads and stays fixed while you seek.
- **COLOR BY TRACK** cycles four colors across tracks. **ROLL TRACK** shows all tracks or one selected track. This filter only affects the display.
- **88-KEY PIANO** shows A0–C8 with octave labels. Active white keys light orange and active black keys light red. **PIANO AUTOZOOM** fits the keyboard to the song’s note range.

### Playlist

1. Select a file, then choose **PLAYLIST → ADD CURRENT**. Repeat for each song.
2. Use **MOVE UP**, **MOVE DOWN** or **REMOVE CURRENT** on the current song. **CLEAR ALL** empties the list.
3. Enable **SHUFFLE** if desired. Choose **PLAY ALL** or select an entry to start there.

The player saves the order in `midiplayer/playlist.txt`, one exact filename per line including the extension. Keep filenames unchanged so entries can be found.

Automatic transitions include two seconds of silence. Stop cancels the gap. Keep the player page open for automatic advance. If you switch pages, the next file waits until you return.

### Playback fixes in 1.6.2

- Repeated notes retrigger. Playback and piano-roll note lengths match Note-Off events by source track, channel and pitch.
- Manual playlist jumps stop active notes before replacing the song data. File reads run outside the sequencer tick.
- Entering COM disk mode requests a stop. Simply hiding the player page to visit SYNTH or TAPE does not request one.

## File support and limits

The [parser](midiplayer/midi_core.cpp) reads SMF formats 0 and 1 with PPQN timing and tempo changes. Format 2 and SMPTE timing are unsupported. The player sends notes through the open-field sequencer interface. External MIDI output depends on OP-1 Field settings. Track and channel velocity controls do not provide independent MIDI output routing.

| Resource | v1.3 | v1.6.2 |
| --- | ---: | ---: |
| MIDI file size | 64 KiB | 512 KiB |
| Stored events including Note-On, Note-Off and tempo | 6,144 | 16,384 |
| Tracks per song | 32 | 256 |

The player uses fixed buffers. A small file can still exceed the event limit. If **OUT OF MEMORY** appears, check the event and track counts as well as the folder contents.

- Up to 512 MIDI files and a 32 KiB directory listing.
- Up to 39 bytes per filename including `.mid`. The extension is case-insensitive.
- Up to 128 playlist entries.

## Build from source

The included `midiplayer/recipe.json` is intended for the [open-field](https://github.com/LaP0573/open-field) build system. Place the `midiplayer` directory in the root of a compatible open-field checkout, then:

```powershell
python -I tools/pack_build.py card --recipe midiplayer/recipe.json --out midiplayer/midiplayer_card.s
python -I tools/pack_build.py build3 --recipe midiplayer/recipe.json --profile profiles/op1f-1.7.3.json --out midiplayer.pack
python -I tools/pack_build.py check --pack midiplayer.pack
```

The generated card source is included in this branch. The first command regenerates it from the recipe. A successful pack check verifies structure only. Hardware behavior still needs confirmation on an OP-1 Field.

## License

MIT. See [LICENSE](LICENSE).
