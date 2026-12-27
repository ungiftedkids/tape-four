# Tape Four

A four-track cassette recorder for Android, with a USB synth as its input. Made for the M-VAVE FM-1.

<img src="docs/recording.png" width="300" alt="Recording track 1"> <img src="docs/playing.png" width="300" alt="Playing two tracks back">

Plug the FM-1 in, press the red key, play. Then play over it, three more times.

- Four tracks with fader, pan and mute, and a tape of 15 minutes, one side of a C30
- Punch in and out, undo, overdubs that land in time
- Tape sound and wobble, as much as you like
- The FM-1 plays through the phone, also when nothing is recorded, and with the screen off
- Out as a 24-bit WAV of the mix, or a clean WAV of each track

Android 10 or newer. **[Get the app](https://github.com/ungiftedkids/tape-four/releases/latest)** ·
**[Manual](docs/MANUAL.md)** · **[All of the playground](https://ungiftedkids.github.io/)**

The FM-1 mixes everything the phone plays into it back into its own USB signal, so the phone never sends sound to the synth: listen on
the phone's speaker or its headphones.

## What is where

- `app/src/main/cpp/engine`: the engine, plain C++ with no Android in it
  - `input_link.h`: the USB clock to the phone's clock, a windowed-sinc resampler steered by a PI loop
  - `tape.*`: four sparse float files, read through mmap, written by the disk thread; undo, crossfaded punch in and out
  - `mixer.h`: faders, pan, tape sound, limiter; `engine.*`: transport, latency-compensated recording, export
- `app/src/main/cpp/jni.cpp`: Oboe streams and JNI
- `Deck.kt`: devices, routing, cassettes, export; `DeckView.kt`: the panel; `DeckService.kt`: sound with the screen off

## Build

    gradle :app:assembleRelease                                        # sdk.dir in local.properties; NDK 27.2, CMake 3.22.1
    hosttest/run.sh                                                    # the engine's tests on a PC
    hosttest/build_jni.sh && gradle :app:testDebugUnitTest             # the whole app on a PC, with a simulated synth

`keystore.properties` (file, alias, password) names your own signing key. It is not in the source.

## Licence

MPL-2.0. Fonts: Barlow Condensed and Reenie Beanie, SIL Open Font License. Sound by [Oboe](https://github.com/google/oboe), Apache 2.0.
Not affiliated with M-VAVE.
