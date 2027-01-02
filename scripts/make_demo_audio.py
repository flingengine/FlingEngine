#!/usr/bin/env python3
"""Make the sounds of the Sandbox audio demo (Assets/Audio) and of the decoder tests (FlingTests/Resources/Data).

Every sound is made here from sine waves and noise, so no other license applies to them. The files are checked in.
Run this only to change them. It needs ffmpeg with libvorbis and libmp3lame.

    python3 scripts/make_demo_audio.py
"""

import math
import pathlib
import random
import struct
import subprocess
import tempfile
import wave

ROOT = pathlib.Path(__file__).resolve().parent.parent
ASSETS = ROOT / "Assets" / "Audio"
TEST_DATA = ROOT / "FlingTests" / "Resources" / "Data"


def write_wav(path, rate, channels):
    """channels: one list of floats for each channel."""
    path.parent.mkdir(parents=True, exist_ok=True)
    frames = bytearray()
    for frame in zip(*channels):
        for sample in frame:
            frames += struct.pack("<h", round(max(-1.0, min(1.0, sample)) * 32767))
    with wave.open(str(path), "wb") as file:
        file.setnchannels(len(channels))
        file.setsampwidth(2)
        file.setframerate(rate)
        file.writeframes(bytes(frames))


def encode(path, rate, channels, *options):
    with tempfile.TemporaryDirectory() as folder:
        source = pathlib.Path(folder) / "source.wav"
        write_wav(source, rate, channels)
        subprocess.run(
            ["ffmpeg", "-y", "-loglevel", "error", "-i", str(source), "-map_metadata", "-1", "-fflags", "+bitexact",
             "-flags:a", "+bitexact", *options, str(path)],
            check=True)


def note(semitones_from_a4):
    return 440.0 * 2.0 ** (semitones_from_a4 / 12.0)


def add_pluck(left, right, rate, start, frequency, level, pan, length):
    """Add a plucked note. It wraps past the end, so the music loops with no gap."""
    count = len(left)
    for i in range(int(length * rate)):
        t = i / rate
        envelope = min(1.0, t / 0.005) * math.exp(-3.5 * t) * min(1.0, (length - t) / 0.05)
        value = level * envelope * (math.sin(2 * math.pi * frequency * t) +
                                    0.35 * math.sin(4 * math.pi * frequency * t))
        at = (int(start * rate) + i) % count
        left[at] += value * (1.0 - pan)
        right[at] += value * pan


def make_music():
    rate = 44100
    beat = 0.25
    chords = [(-12, -9, -5, 0), (-16, -9, -4, 0), (-21, -9, -5, 3), (-14, -10, -5, 2)]
    seconds = len(chords) * 8 * beat
    left = [0.0] * int(seconds * rate)
    right = [0.0] * int(seconds * rate)
    for bar, chord in enumerate(chords):
        for step in range(8):
            tone = chord[(0, 2, 1, 3, 2, 3, 1, 2)[step]]
            add_pluck(left, right, rate, (bar * 8 + step) * beat, note(tone), 0.22, 0.3 + 0.4 * (step % 2), 1.2)
        add_pluck(left, right, rate, bar * 8 * beat, note(chord[0] - 12), 0.3, 0.5, 2.0)
    return rate, [left, right]


def make_menu_music():
    rate = 44100
    seconds = 6.0
    count = int(seconds * rate)
    # Whole cycles in the length of the file, so it loops with no step
    tones = [round(note(n) * seconds) / seconds for n in (-21, -14, -9, -5)]
    channels = []
    for side in range(2):
        channel = []
        for i in range(count):
            t = i / rate
            value = 0.0
            for k, tone in enumerate(tones):
                swell = 0.6 + 0.4 * math.sin(2 * math.pi * (t / seconds * (1 + k % 2) + 0.25 * k + 0.5 * side))
                value += 0.11 * swell * math.sin(2 * math.pi * tone * t)
            channel.append(value)
        channels.append(channel)
    return rate, channels


def make_hum():
    rate = 22050
    count = rate
    return rate, [[0.35 * math.sin(2 * math.pi * 110 * i / rate) + 0.2 * math.sin(2 * math.pi * 220 * i / rate) +
                   0.12 * math.sin(2 * math.pi * 330 * i / rate) * (1 + math.sin(2 * math.pi * 8 * i / rate))
                   for i in range(count)]]


def make_ping():
    rate = 22050
    count = int(0.6 * rate)
    return rate, [[0.7 * min(1.0, i / 40) * math.exp(-7 * i / rate) * min(1.0, (count - i) / 200) *
                   (math.sin(2 * math.pi * 1320 * i / rate) + 0.4 * math.sin(2 * math.pi * 2640 * i / rate)) / 1.4
                   for i in range(count)]]


def make_click():
    rate = 22050
    count = int(0.04 * rate)
    noise = random.Random(1)
    return rate, [[0.6 * math.exp(-160 * i / rate) * min(1.0, i / 8) *
                   (0.7 * math.sin(2 * math.pi * 1800 * i / rate) + 0.3 * noise.uniform(-1, 1))
                   for i in range(count)]]


def make_test_tone():
    """Left: 440 Hz at 0.5. Right: 880 Hz at 0.25."""
    rate = 44100
    count = rate // 2
    return rate, [[0.5 * math.sin(2 * math.pi * 440 * i / rate) for i in range(count)],
                  [0.25 * math.sin(2 * math.pi * 880 * i / rate) for i in range(count)]]


def main():
    ASSETS.mkdir(parents=True, exist_ok=True)
    TEST_DATA.mkdir(parents=True, exist_ok=True)
    encode(ASSETS / "DemoMusic.ogg", *make_music(), "-c:a", "libvorbis", "-q:a", "3")
    encode(ASSETS / "DemoMenu.mp3", *make_menu_music(), "-c:a", "libmp3lame", "-b:a", "96k")
    write_wav(ASSETS / "DemoHum.wav", *make_hum())
    write_wav(ASSETS / "DemoPing.wav", *make_ping())
    write_wav(ASSETS / "DemoClick.wav", *make_click())
    write_wav(TEST_DATA / "tone.wav", *make_test_tone())
    encode(TEST_DATA / "tone.ogg", *make_test_tone(), "-c:a", "libvorbis", "-q:a", "5")
    encode(TEST_DATA / "tone.mp3", *make_test_tone(), "-c:a", "libmp3lame", "-b:a", "128k")


if __name__ == "__main__":
    main()
