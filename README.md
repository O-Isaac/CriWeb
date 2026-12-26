# CriWeb

Turns **CriWare USM** video into a **fragmented MP4** (H.264/VP9 + AAC-LC) and **CPK** audio banks into **M4A (AAC-LC)** or WAV, all ready for browsers.
C++23 core with nanobind bindings. No ffmpeg, no temporary files and no Python runtime dependencies.

<p align="center">
  <a href="https://github.com/O-Isaac/CriWeb/releases">
    <img src="https://img.shields.io/github/v/release/O-Isaac/CriWeb?include_prereleases&label=release&color=2ea44f" alt="GitHub release">
  </a>
  <a href="https://github.com/O-Isaac/CriWeb/actions/workflows/wheels.yml">
    <img src="https://img.shields.io/github/actions/workflow/status/O-Isaac/CriWeb/wheels.yml?label=CI&color=2ea44f" alt="CI status">
  </a>
  <a href="#">
    <img src="https://img.shields.io/badge/Python-3.10%2B-blue?logo=python" alt="Python">
  </a>
  <a href="#">
    <img src="https://img.shields.io/badge/C%2B%2B-23-blue?logo=c%2B%2B" alt="C++23">
  </a>
  <a href="https://github.com/O-Isaac/CriWeb/stargazers">
    <img src="https://img.shields.io/github/stars/O-Isaac/CriWeb?style=social" alt="Stars">
  </a>
  <a href="https://github.com/O-Isaac/CriWeb/network/members">
    <img src="https://img.shields.io/github/forks/O-Isaac/CriWeb?style=social" alt="Forks">
  </a>
  <a href="https://github.com/O-Isaac/CriWeb/issues">
    <img src="https://img.shields.io/github/issues/O-Isaac/CriWeb?color=ff6b6b" alt="Issues">
  </a>
</p>

## 🚀 What it does

CriWeb remuxes CriWare **USM** containers (the video format used in many games) into **fragmented MP4** (`fMP4`) that can be played directly in the browser with `<video>` or MediaSource Extensions — all in memory, frame by frame.

- 🎬 **USM → fragmented MP4** — one fragment at a time, ready for streaming; video is remuxed without re-encoding and audio is AAC-LC (FLAC optional)
- 🎵 **CPK → M4A (AAC-LC) / WAV** — smaller browser-friendly audio in memory, with exact `Content-Length`
- ⚡ **In memory** — no temporary files, no ffmpeg at runtime
- 🔑 **Automatic key recovery** — encrypted HCA / masked ADX keys are recovered and verified
- 🧬 **C++23 + nanobind** — native speed with a clean Python API
- 📦 **Prebuilt wheels** — Linux x86-64 (glibc 2.28+) and Windows x86-64 for Python 3.12 / 3.13 / 3.14

## 📦 Install

Download the wheel for your platform from the **Releases** page and run:

```bash
pip install criweb-*.whl
```

Or build from source:

```bash
pip install .                    # GCC 15+ (Linux) or Visual Studio 2026 (Windows)
./scripts/build_with_zig.sh      # Linux without GCC 15: builds with clang from pip
```

## ⚡ Quick start

```python
import criweb

# Read the USM file
usm_bytes = open("movie.usm", "rb").read()

# Remux to fragmented MP4 (key is recovered automatically if needed)
video = criweb.remux(usm_bytes)

print(video.key)                    # key used (None = not encrypted)
print(video.content_type)           # e.g. video/mp4; codecs="avc1.64001e,mp4a.40.2"
print(video.codecs)                 # e.g. ["avc1.64001e", "mp4a.40.2"]

for chunk in video:                 # header first, then ~1 s per fragment
    ...                             # serve chunk over HTTP or write to disk
```

Known key — skip recovery:

```python
video = criweb.remux(usm_bytes, key=0x0030D9E8A1B2C3)
```

Audio options:

```python
video = criweb.remux(usm_bytes, audio_codec="auto", audio_bitrate=0)
# audio_codec: "auto" = AAC-LC when supported, else FLAC (default)
#              "aac"  = force AAC-LC (raises UsmError if unsupported)
#              "flac" = lossless FLAC track (legacy behaviour)
# audio_bitrate: bits/s; 0 = 64 kbps mono / 128 kbps stereo
```

Recover a key from several files:

```python
key = criweb.recover_key(usm1, usm2)   # tries files until the key is verified
```

FastAPI endpoint example: see [`example_fastapi.py`](example_fastapi.py).

## 🎵 Audio: CPK → M4A (AAC-LC) / WAV

`decode_audio` takes the raw bytes of a `.cpk.bytes` audio file (a CPK holding an `.acb` and an
`.awb` bank), decodes every track of the bank and returns **one M4A file with an AAC-LC track**
(default) or one 16-bit PCM WAV (`format="wav"`). In memory only, no temporary files or cache.

```python
audio = criweb.decode_audio(content, key=your_game_key)
audio.content_type   # "audio/mp4" (default) or "audio/wav" for format="wav"
audio.format         # "m4a" or "wav"
audio.length         # total output size in bytes (use it as Content-Length)
audio.duration       # seconds
audio.sample_rate, audio.channels, audio.tracks
audio.bitrate        # bits/s for M4A (0 for WAV)
for chunk in audio:  # 256 KiB blocks by default (chunk_size=...)
    ...
```

Options:

```python
criweb.decode_audio(content, key=..., format="auto")         # default: M4A, fallback WAV
criweb.decode_audio(content, key=..., format="m4a")          # "mp4"/"aac" are aliases
criweb.decode_audio(content, key=..., format="wav")          # legacy PCM WAV
criweb.decode_audio(content, key=..., bitrate=96000)         # bits/s; 0 = 64k mono / 128k stereo
```

- Tracks are concatenated in bank order (voice banks hold many short lines). Cue names, order and
  volumes in the `.acb` are **ignored**, and loop points are not applied: each track plays once.
- Default M4A is much smaller than WAV/FLAC and plays in Chrome, Firefox, Safari/iOS and Edge.
  The encoder priming samples and final sample duration are recorded in an MP4 edit list, so
  duration and concatenation are exact in players that honor it. The M4A is assembled in memory
  so `audio.length` is exact for `Content-Length`.
- AAC-LC supports 1–2 channels and standard sample rates (8, 11.025, 12, 16, 22.05, 24, 32, 44.1,
  48, 64, 88.2, 96 kHz), at 4–160 kbps per channel (capped at 6× the sample rate per channel).
  With `format="auto"`, other inputs fall back to WAV; forcing `format="m4a"` raises
  `UnsupportedCodecError`. `bitrate` out of range raises `ValueError`.
- Codecs: HCA (plain or encrypted, including AWB subkeys) and unencrypted ADX.
- `key=0` means "no key". Encrypted audio then raises `DecryptionError`; so does a wrong key.
  No key recovery is attempted. A track of pure silence decodes the same with any key, so a wrong
  key cannot be detected on it (the output is still correct silence).
- All tracks must share sample rate and channel count, otherwise `IncompatibleTracksError`.

All errors derive from `criweb.AudioError` (a `ValueError`): `InvalidCpkError`, `MissingAwbError`,
`NoTracksError`, `UnsupportedCodecError`, `IncompatibleTracksError`, `DecryptionError`.

## 🔑 Key recovery

A key is accepted only when the **audio** verifies it — CriWeb never guesses from the video.

| Format | Recovery |
|--------|----------|
| Encrypted HCA | runs on the HCA track itself |
| Masked ADX | CriCodecs recovery, audio score ≥ 0.9 |

If the key cannot be verified, `KeyRecoveryError` is raised. A game usually uses a single key, so store it and pass it on later calls.

## ⚠️ Limitations

- **USM without audio:** nothing to verify, so it's treated as **not encrypted**. If it is encrypted the output is corrupt — pass the key.
- **Wrong `key=`:** raises no error; video and audio come out corrupt. Recovered keys are verified.
- HCA audio may differ by 1 step (out of 32767) between compilers.
- **AAC-LC audio is lossy:** the default remux audio track and default CPK output reduce size by
  encoding AAC-LC; use `audio_codec="flac"` or `format="wav"` for lossless output. AAC supports
  only 1–2 channels and standard sample rates (8–96 kHz listed above); `remux` falls back to FLAC
  automatically unless `audio_codec="aac"` is forced.
- **AAC trailing padding:** encoder priming and the final sample duration are recorded with an MP4
  edit list (M4A and fragmented MP4), so players that honor it play the exact duration. Some
  decoders, including older ffmpeg versions piped to raw PCM, may ignore the end trim and emit up
  to one extra padded AAC frame (< 24 ms) of trailing silence.
- **Safari / iOS:** `<video src>` requires `Range` requests, which `StreamingResponse` does not serve. Serve the whole MP4 from memory with Range support, or use MediaSource.
- The whole input is required. Before the first byte the video is scanned once (ADX audio is fully decoded); HCA and everything else is processed fragment by fragment.
- Not supported: MPEG-1/2, alpha channel, subtitles, AHX, 10/12-bit VP9, field-interlaced H.264 and H.264 with `pic_order_cnt_type=1`.

## 🏗️ Vendored code

`vendor/CriCodecs` is CriCodecs 1.2.0 (by Youjose) without its CLI. CriWeb adds `hca/criweb_hca.hpp`, one block at the end of `hca/hca_decoder.cpp` and one field (`consumed_bits`) in `hca/hca_frame.hpp`. The package received had no license file: confirm the license before publishing or redistributing.

`vendor/vo-aacenc` is the VisualOn AAC-LC encoder (`vo-aacenc`, commit `a277487e051e92e99a532294eed3c673f4d879f2` from `https://github.com/mstorsjo/vo-aacenc`) licensed under Apache-2.0; its `COPYING`, `NOTICE` and `VERSION` files are included. It is compiled as a static C library and used only for AAC-LC encoding.

## 🧪 Tests

```bash
pip install pytest cricodecs==1.2.0 && pytest   # needs ffmpeg and ffprobe
```

The samples are USM/CPK files generated with CriCodecs, not game files. Tests validate M4A, WAV,
fragmented MP4 (including AAC fallback/bitrate options) with `ffmpeg`/`ffprobe`.

## 🤝 Contributing

CriWeb follows [Conventional Commits](https://www.conventionalcommits.org/). Prefix your commit messages with `feat:`, `fix:`, `perf:`, `docs:`, `refactor:`, `test:`, `build:` or `ci:`. Release notes are generated automatically with [git-cliff](https://git-cliff.org) from these tags.

```bash
git commit -m "feat: add support for VP9 alpha track"
```

To release a new version:

```bash
git tag v0.3.0
git push origin v0.3.0
```

The GitHub Actions workflow builds and publishes the wheels on every tag.

## 🗺️ Roadmap

- [x] USM → fragmented MP4 remuxing
- [x] Automatic encrypted key recovery (HCA / ADX)
- [x] Prebuilt wheels (Linux + Windows)
- [x] Browser-friendly AAC-LC audio (M4A + fMP4)
- [ ] macOS wheels
- [ ] Subtitle track support
- [ ] 10/12-bit VP9 support

## 📄 License

CriWeb itself is provided as-is. Vendored code (`vendor/CriCodecs`) is CriCodecs 1.2.0 by Youjose and had no license file in the received package — confirm the license before publishing or redistributing. `vendor/vo-aacenc` is Apache-2.0 (see its `COPYING` and `NOTICE`).

## 🆘 Support

Found a bug or have a question? Open an [issue](https://github.com/O-Isaac/CriWeb/issues) on GitHub.

<p align="center">
  Made with ❤️ and C++23
</p>
