"""CriWeb: CriWare USM -> browser-ready MP4, in memory and without ffmpeg."""
from ._core import (AudioError, AudioStream, Converter, DecryptionError, IncompatibleTracksError,
                    InvalidCpkError, KeyRecoveryError, MissingAwbError, NoTracksError,
                    UnsupportedCodecError, UsmError, recover_one)

__all__ = ["remux", "recover_key", "Converter", "UsmError", "KeyRecoveryError",
           "decode_audio", "AudioStream", "AudioError", "InvalidCpkError", "MissingAwbError",
           "NoTracksError", "UnsupportedCodecError", "IncompatibleTracksError", "DecryptionError"]


def remux(data: bytes, key: int | None = None, audio_channel: int | None = 0,
          fragment_seconds: float = 1.0, audio_codec: str = "auto",
          audio_bitrate: int = 0) -> Converter:
    """Return an iterator of fragmented MP4 bytes (header first, then one fragment per step).

    audio_codec="auto" (default) encodes the audio track as AAC-LC inside the MP4 and
    falls back to FLAC if it cannot be represented in AAC. "aac" forces AAC (raises
    UsmError if unsupported) and "flac" keeps lossless FLAC. audio_bitrate=0 picks
    64 kbps mono / 128 kbps stereo; video is always remuxed without re-encoding.
    key=None: if the USM is encrypted, the key is recovered from the audio and exposed as .key.
    """
    return Converter(data, key, audio_channel, fragment_seconds, audio_codec, audio_bitrate)


def decode_audio(content: bytes, key: int = 0, chunk_size: int = 256 * 1024,
                 format: str = "auto", bitrate: int = 0) -> AudioStream:
    """Decode the AWB bank of a .cpk.bytes file into browser-playable audio.

    format="auto" (default) encodes AAC-LC in M4A when possible (1-2 channels,
    standard sample rates) and falls back to 16-bit PCM WAV otherwise.
    Use format="m4a" (alias "aac") or format="wav" to force an output; bitrate=0
    picks 64 kbps mono / 128 kbps stereo. All tracks are concatenated in bank order.
    key=0 means "no key": encrypted audio raises DecryptionError, as does a wrong
    key. No key recovery is attempted. The result has content_type, length (bytes),
    duration (seconds), sample_rate, channels, tracks, format and bitrate.
    Every error is a subclass of AudioError.
    """
    return AudioStream(content, key, chunk_size, format, bitrate)


def recover_key(*datas: bytes, audio_channel: int = 0) -> int | None:
    """Try several USM files from the same game until one verifies the key.

    Returns None if none is encrypted. Raises KeyRecoveryError if no key could be verified.
    Only the low 56 bits are recovered, which are the ones the cipher uses.
    """
    error = None
    for data in datas:
        try:
            key = recover_one(data, audio_channel)
        except KeyRecoveryError as exc:
            error = exc
            continue
        if key is not None:
            return key
    if error:
        raise error
    return None
