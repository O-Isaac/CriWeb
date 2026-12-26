# Changelog

Release notes are also generated with git-cliff on each tag.

## 0.3.0 - 2026-12-26

### Features

- `decode_audio` now defaults to browser-friendly **M4A with AAC-LC** (much smaller than WAV);
  `format="wav"` keeps the legacy 16-bit PCM WAV output, and `bitrate` selects 4-160 kbps per
  channel (default 64 kbps mono / 128 kbps stereo).
- `remux` now muxes **AAC-LC** audio inside fragmented MP4 by default, with configurable
  `audio_bitrate`; `audio_codec="flac"` keeps lossless FLAC and `"auto"` falls back to FLAC when
  AAC cannot represent the track (more than 2 channels / non-standard sample rate).
- Embedded VisualOn `vo-aacenc` (Apache-2.0) in `vendor/vo-aacenc`; still no runtime dependencies.
- New properties on audio results: `AudioStream.format` and `AudioStream.bitrate`.

### Fixes

- Set `pyproject.toml` version (now `0.3.0`) consistently with the release tag so wheel filenames
  and the flat release index resolve the requested version.
- CI release job verifies the tag matches `pyproject.toml` and all six wheel names.
- `example_fastapi.py` serves the new M4A content type/extension and video codec MIME type.

### Compatibility

- Existing positional arguments are unchanged; new arguments are optional keyword arguments.
- WAV (`decode_audio(..., format="wav")`) and FLAC (`remux(..., audio_codec="flac")`) preserve
  the previous lossless outputs.
