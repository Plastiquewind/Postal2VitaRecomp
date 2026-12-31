# Sound

State on 2026-12-27 (run 48): effects, speech and music play on the Vita. Measured in `suburbs-3` unless it says otherwise.

## Route

The game's own `ALAudio.dll` decides what plays, where and how loud. It is translated like the rest. The host takes the place of the two libraries below it:

    ALAudio (lifted) -> vita/host/sound.c (OpenAL: sources, buffers, mixer) -> sound_out.c (the console's speakers)
                     -> vita/host/music.c (vorbisfile) -> vorbis.c (decoder)

- **Mixer:** 44.1 kHz, stereo, 1024 frames at a time, up to 64 voices as in the game's settings. Distance and Doppler effect follow OpenAL 1.1. When all voices together
  are too loud, the whole gets quieter for a moment.
- **Threads:** the mixer, the music's decoder and the reader of samples run on the fourth processor when the plugin CapUnlocker allows it, otherwise on the third. The game's thread is tied to the first one, the renderer's to the second.
- **Music:** `ov_read` gives the game a note of 16 bytes for each piece. The mixer finds the decoder's memory through it, so nothing is copied.
- **Memory** lies outside the game's heap: pieces of 8 MB, up to three, each taken when the ones before are full. A sound of more than 2 MB has a block of its own
  and gives it back. That is for films, whose sound is one piece (17 MB in `MovieIntro`).
- When the memory is full, the sound that was not played for the longest time goes, and the game loads it again when it wants it. A sound for which there is still no
  room is silent and tried again the next time. As an error it made the game's heap grow until it was full (`run47b`).

`UsePrecache` in `Postal2.ini` must be `False`: with it the game loads every sound of a level at the start, more than fits. `tools/boot.py` sets it in the file for the
console. `-nosound` in `args.txt` turns sound off for a comparison.

## What it costs on the Vita

| Milliseconds a frame, at the start of `suburbs-3` | standing | turning |
| --- | --- | --- |
| before, no sound (`run47a`) | 48 to 51 | 66 to 69 |
| with sound, the game's thread not tied (`run47`) | 73 to 75 | 92 to 97 |
| **with sound, tied (`run48`)** | **45 to 49** | **53 to 61** |
| the same build with `-nosound` (`run48n`) | 36 to 38 | 50 to 52 |

One run each, and each number is the mean of about ten seconds.

- **The game's thread has to be tied to a processor.** The system moved it whenever the mixer needed the third one, and on the second it kept the renderer from
  running: the game then waited 17 ms a frame in `Viewport::Unlock` for a renderer that had not started. Even without sound, tying it is a gain.
- **Mixing** takes 4 to 5 ms of every 23, with 58 to 64 voices. Decoding music takes 5 % of the time it plays.
- **`UALAudioSubsystem::Update`** takes about 5.5 ms a frame in the game's thread. That is most of what sound costs now, and it was not examined further.
- **Loading** a sound when it is first wanted mostly takes under 30 ms; the longest was 62 (`run48f`, a fight and then another level).
- **Memory:** 3.4 MB of sounds after a minute at the start, 8.8 MB after a walk and a fight. Main memory outside the heap: 42 MB free before, 34 with one piece, 26
  with two.

## Made faster

In `vita/host/sound_actors.c`, compared with the original on the PC (`boot_check`):

- For each sound that starts, the game searched all actors of the level (about 4,500) for a running film and for the player who gets subtitles. Their numbers are kept
  now. 0 wrong, in `suburbs-3`, `suburbs-1`, `Brewery` and `Church`; in none of these searches was a film running.
- For each voice in every frame it asked with two line checks whether something is in the way. An answer is kept for 0.2 to 0.3 seconds, or until one of the two has
  moved two metres. This is a difference to the original: 0.2 to 0.7 % of the kept answers were out of date.

In a fight the search made up about half of sound's cost. The small functions that `Update` calls about 70 times for each voice are written out where they are called
(`ELEMENTS` in `tools/tune.py`), and `ALAudio` is not compiled by the recorded counts, which come from runs without sound; both together gained little.

## On the fourth processor (run 244, 1 January 2027)

The fourth processor belongs to the system. With the plugin CapUnlocker a program may use it. Before the first thread of sound starts, `sound_out.c` tries a thread there and asks it where it runs; if that
fails, sound stays on the third processor as before. `-threecores` on the command line keeps it there in any case. The log says which one it is.

`do trial 29` in a measuring build moves the threads every 8 frames between the two, in `suburbs-3`, 60 frames each way a round:

| place | rounds | fourth, ms a frame | third, ms a frame | rounds in which the fourth was faster |
| --- | --- | --- | --- | --- |
| three places in the street, quiet | 31 | 29.1 | 30.0 | 31 |
| pistol fight | 12 | 35.5 | 36.0 | 10 |

The likely reason for the gain, not measured by itself: the helpers on the third processor no longer wait for the mixer. A mix itself takes longer on the fourth, 5.7 ms instead of 4.9 with 64 voices. While the two took turns
none took longer than the 23 ms of a buffer. Before that, one of some 2,150 on the fourth did, with 23.7 ms; its cause was not looked for.

**Long mixes on the fourth.** In two of six later starts (run 245) one stretch of 430 mixes had two that were late, the longest 90 and 100 ms: a gap that can be heard. Both stretches lie around the time when the test
went to the home screen and back, so the system's own work there is the likely cause, which was not proved. In 143 older logs with sound on the third processor, 2,016 stretches, none took over 20 ms.

**What does not belong there** (runs 245 and 246, taken out again):

- The threads that read ahead and write saves. Three starts each way in turn: reading `suburbs-2` took 38.5 to 38.7 s instead of 37.9 to 38.1 on the renderer's processor, which rests then, and the
  autosave of `suburbs-3` 14.6 to 14.7 s instead of 14.4. The start of the app took the same, 77 to 79 s.
- The thread that writes the log and keeps the console awake: 27.18 ms a frame instead of 27.04, slower in 12 of 17 rounds, in `suburbs-2` when quiet. That is no gain, and hardly a loss.

Not tested: a console without CapUnlocker, films, other levels, and how it sounds to the ear, as the run was silent.

## The game waited for the mixer (runs 247 to 249b, 1 January 2027)

The mixer held a lock while it mixed a voice and took it again at once for the next one. The game's thread, which sleeps between its tries, mostly got in only when the whole mix was done. In a timed fight
(run 247) the sound's update took up to 37 ms in one frame. Now the mixer holds the lock only to copy a voice and to write back how far it got (`mix_one` in `sound.c`). Samples that the game lets go meanwhile are freed afterwards.

The game's waits in a fight of about two minutes in `suburbs-3`, sound on either processor in turns of 8 frames (`LOCK` lines of a measuring build):

| | waits | together | longest | over 1 ms |
| --- | --- | --- | --- | --- |
| before (run 248), sound on the fourth / third | 236 / 169 | 805 / 448 ms | 12.3 / 5.3 ms | 212 / 137 |
| now (run 249b) | 14 / 12 | 5 / 5 ms | 0.5 / 0.6 ms | 0 / 0 |

Streams, music that is, are still mixed with the lock. On the PC a run with 0.6 MB for sounds, which drops and refuses some, went through. **Known fault, older than this:** `EastMall` with only 1.2 MB (`P2_SOUND_MB=1.2`) ends
with a fault in `alDeleteBuffers` when a sound has to go while a piece of music is opened. The Vita has 24 MB for sounds and has needed 8.8 at most in the runs here, so it was not seen there.

## Tests

- `python tools/vorbis_check.py`: each of the game's 20 music files, against the game's own decoder. The largest difference is 1 of 32,768.
- `python tools/boot.py --sound --name NAME ...`: the PC test with sound, in `build/NAME/sound.wav`; `tools/sound_look.py` shows how loud it is, second by second.
- `P2_ENV="P2_EARS=1"`: the log names each sound that is loaded, and where the voices are. A sound on the right is louder on the right, and changes sides after turning.
- `P2_ENV="P2_SOUND_MB=0.6"`: too little memory, for dropping and silent sounds.
- Changing the level, a real exit and loading a save: no old level stays in memory. The change from `suburbs-3` to `suburbs-1` was also
  tried on the Vita (`run48f`), the other two on the PC only. For that `level_change.c` stops the old level's sounds first.
- `do trial 4` in a measuring build switches sound off and on every 8 frames. It says what mixing and `Update` cost, and missed the 17 ms of the renderer.

Not tested: films on the console, and an hour of play.

**The profiler (`tools/vita_profile.py`) ended or stopped the game in most runs with sound.** It changes the protection of a page 250 times a second, and once the mixer ran into
a fault next to it (`run47w`). The sound threads sleep meanwhile now, which did not help. Profile with `-nosound`, or use a measuring build.
