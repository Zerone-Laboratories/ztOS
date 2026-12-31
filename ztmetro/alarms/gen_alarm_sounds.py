#!/usr/bin/env python3
"""Generate clean, looping 48 kHz 16-bit PCM WAV alarm tones for ztOS Alarms."""
import math
import os
import struct
import sys
import wave

RATE = 48000

def write_wav(path, samples):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    peak = max((abs(s) for s in samples), default=1.0) or 1.0
    scale = 28000.0 / peak
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(RATE)
        frames = bytearray()
        for s in samples:
            v = int(max(-32767, min(32767, s * scale)))
            frames += struct.pack("<hh", v, v)
        wf.writeframes(frames)

def env_ad(t, dur, atk=0.008, rel=0.06):
    if t < 0 or t >= dur:
        return 0.0
    if t < atk:
        return t / atk
    if t > dur - rel:
        return max(0.0, (dur - t) / rel)
    return 1.0

def tone_note(samples, start, dur, freq, amp=1.0, harmonics=(1.0, 0.28, 0.1), decay=3.2):
    i0 = int(start * RATE)
    n = int(dur * RATE)
    total = len(samples)
    for i in range(n):
        idx = (i0 + i) % total
        t = i / RATE
        e = env_ad(t, dur, 0.006, min(0.05, dur * 0.35)) * math.exp(-decay * t)
        val = 0.0
        for h_i, h_amp in enumerate(harmonics, start=1):
            val += h_amp * math.sin(2.0 * math.pi * freq * h_i * t)
        samples[idx] += amp * e * val

def make_alarm_1():
    # Classic WP 8.1 bright double-chime alarm pulse (2.0s loop)
    dur = 2.0
    s = [0.0] * int(RATE * dur)
    for beat in (0.0, 0.22, 0.44):
        tone_note(s, beat, 0.18, 1046.5, 0.9, (1.0, 0.35, 0.12), 4.0)
        tone_note(s, beat, 0.18, 1318.5, 0.55, (1.0, 0.2), 5.0)
    for beat in (0.95, 1.17, 1.39):
        tone_note(s, beat, 0.18, 1046.5, 0.9, (1.0, 0.35, 0.12), 4.0)
        tone_note(s, beat, 0.18, 1318.5, 0.55, (1.0, 0.2), 5.0)
    return s

def make_alarm_2():
    # Gentle ascending marimba arpeggio (2.4s loop)
    dur = 2.4
    s = [0.0] * int(RATE * dur)
    notes = [(0.00, 523.25), (0.18, 659.25), (0.36, 783.99), (0.54, 1046.50),
             (1.05, 587.33), (1.23, 739.99), (1.41, 880.00), (1.59, 1174.66)]
    for st, f in notes:
        tone_note(s, st, 0.38, f, 0.85, (1.0, 0.25, 0.06), 5.5)
    return s

def make_alarm_3():
    # Crisp twin-bell mechanical ring (2.2s loop)
    dur = 2.2
    s = [0.0] * int(RATE * dur)
    for i in range(12):
        st = i * 0.075
        tone_note(s, st, 0.07, 2120.0 + (i % 2) * 180.0, 0.7, (1.0, 0.4, 0.25), 14.0)
        tone_note(s, st, 0.07, 3180.0, 0.35, (1.0, 0.15), 18.0)
    return s

def make_alarm_4():
    # Warm electric piano chord swell (3.2s loop)
    dur = 3.2
    s = [0.0] * int(RATE * dur)
    chords = [
        (0.0, [261.63, 329.63, 392.00, 493.88]),
        (1.6, [293.66, 369.99, 440.00, 554.37]),
    ]
    for st, freqs in chords:
        for f in freqs:
            tone_note(s, st, 1.35, f, 0.45, (1.0, 0.18, 0.05), 1.8)
            tone_note(s, st + 0.04, 1.25, f * 2.0, 0.18, (1.0, 0.1), 2.8)
    return s

def make_alarm_5():
    # Modern digital pulse beep (2.0s loop)
    dur = 2.0
    s = [0.0] * int(RATE * dur)
    for st in (0.0, 0.16, 0.32, 0.48):
        tone_note(s, st, 0.10, 1480.0, 0.85, (1.0, 0.15), 2.5)
    for st in (1.0, 1.16):
        tone_note(s, st, 0.10, 1760.0, 0.9, (1.0, 0.15), 2.5)
    return s

def make_alarm_6():
    # Bright bell melody (3.0s loop)
    dur = 3.0
    s = [0.0] * int(RATE * dur)
    mel = [(0.0, 880.0), (0.3, 1108.73), (0.6, 1318.51), (0.9, 1760.0),
           (1.5, 1318.51), (1.8, 1108.73), (2.1, 880.0)]
    for st, f in mel:
        tone_note(s, st, 0.55, f, 0.75, (1.0, 0.3, 0.08), 4.2)
    return s

def make_pure():
    # Soft pure sine chime (3.6s loop)
    dur = 3.6
    s = [0.0] * int(RATE * dur)
    notes = [(0.0, 659.25), (0.45, 783.99), (0.90, 987.77), (1.80, 1046.5), (2.25, 987.77), (2.70, 783.99)]
    for st, f in notes:
        tone_note(s, st, 0.9, f, 0.75, (1.0, 0.06), 2.4)
    return s

def make_silk():
    # Smooth ambient harmonic pad + gentle shimmer (4.0s loop)
    dur = 4.0
    s = [0.0] * int(RATE * dur)
    for f, st in [(392.0, 0.0), (493.88, 0.25), (587.33, 0.5), (783.99, 0.75),
                  (329.63, 2.0), (392.0, 2.25), (493.88, 2.5), (659.25, 2.75)]:
        tone_note(s, st, 1.4, f, 0.42, (1.0, 0.12, 0.04), 1.6)
    return s

def main():
    out = sys.argv[1] if len(sys.argv) > 1 else "/usr/local/share/sounds/ztos/alarm"
    items = [
        ("alarm 1.wav", make_alarm_1),
        ("alarm 2.wav", make_alarm_2),
        ("alarm 3.wav", make_alarm_3),
        ("alarm 4.wav", make_alarm_4),
        ("alarm 5.wav", make_alarm_5),
        ("alarm 6.wav", make_alarm_6),
        ("Pure.wav", make_pure),
        ("Silk.wav", make_silk),
    ]
    for name, fn in items:
        p = os.path.join(out, name)
        write_wav(p, fn())
        print(f"wrote {p}")

if __name__ == "__main__":
    main()
