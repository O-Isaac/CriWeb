# CriWeb

![CriWeb banner](assets/banner.png)

Turns the bytes of a **CriWare USM** video into a **fragmented MP4** that browsers can play.
C++23 core with nanobind bindings. No ffmpeg, no temporary files and no Python runtime dependencies.

<p align="center">
  <a href="https://github.com/O-Isaac/CriWeb/releases">
    <img src="https://img.shields.io/github/v/release/O-Isaac/CriWeb?include_prereleases&label=release&color=2ea44f" alt="GitHub release">
  </a>
  <a href="https://github.com/O-Isaac/CriWeb/actions/workflows/wheels.yml">
    <img src="https://img.shields.io/github/actions/workflow/status/O-Isaac/CriWeb/wheels.yml?label=CI&color=2ea44f" alt="CI status">
  </a>
  <a href="https://pypi.org/project/criweb/">
    <img src="https://img.shields.io/pypi/v/criweb?color=2ea44f" alt="PyPI">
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

- 🎬 **USM → fragmented MP4** — one fragment at a time, ready for streaming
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
print(video.content_type)           # e.g. video/mp4; codecs="avc1.64001e,flac"

for chunk in video:                 # header first, then ~1 s per fragment
    ...                             # serve chunk over HTTP or write to disk
```

Known key — skip recovery:

```python
video = criweb.remux(usm_bytes, key=0x0030D9E8A1B2C3)
```

Recover a key from several files:

```python
key = criweb.recover_key(usm1, usm2)   # tries files until the key is verified
```

FastAPI endpoint example: see [`example_fastapi.py`](example_fastapi.py).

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
- **Safari / iOS:** `<video src>` requires `Range` requests, which `StreamingResponse` does not serve. Serve the whole MP4 from memory with Range support, or use MediaSource.
- The whole input is required. Before the first byte the video is scanned once (ADX audio is fully decoded); HCA and everything else is processed fragment by fragment.
- Not supported: MPEG-1/2, alpha channel, subtitles, AHX, 10/12-bit VP9, field-interlaced H.264 and H.264 with `pic_order_cnt_type=1`.

## 🏗️ Vendored code

`vendor/CriCodecs` is CriCodecs 1.2.0 (by Youjose) without its CLI. CriWeb adds `hca/criweb_hca.hpp` and one block at the end of `hca/hca_decoder.cpp`. The package received had no license file: confirm the license before publishing or redistributing.

## 🧪 Tests

```bash
pip install pytest cricodecs==1.2.0 && pytest   # needs ffmpeg
```

The samples are USM files generated with CriCodecs, not game files.

## 🤝 Contributing

CriWeb follows [Conventional Commits](https://www.conventionalcommits.org/). Prefix your commit messages with `feat:`, `fix:`, `perf:`, `docs:`, `refactor:`, `test:`, `build:` or `ci:`. Release notes are generated automatically with [git-cliff](https://git-cliff.org) from these tags.

```bash
git commit -m "feat: add support for VP9 alpha track"
```

To release a new version:

```bash
git tag v0.2.0
git push origin v0.2.0
```

The GitHub Actions workflow builds and publishes the wheels on every tag.

## 🗺️ Roadmap

- [x] USM → fragmented MP4 remuxing
- [x] Automatic encrypted key recovery (HCA / ADX)
- [x] Prebuilt wheels (Linux + Windows)
- [ ] macOS wheels
- [ ] Subtitle track support
- [ ] 10/12-bit VP9 support

## 📄 License

CriWeb itself is provided as-is. Vendored code (`vendor/CriCodecs`) is CriCodecs 1.2.0 by Youjose and had no license file in the received package — confirm the license before publishing or redistributing.

## 🆘 Support

Found a bug or have a question? Open an [issue](https://github.com/O-Isaac/CriWeb/issues) on GitHub.

<p align="center">
  Made with ❤️ and C++23
</p>
