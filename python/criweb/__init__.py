"""CriWeb: CriWare USM -> browser-ready MP4, in memory and without ffmpeg."""
from ._core import (AudioError, AudioStream, Converter, DecryptionError, IncompatibleTracksError,
                    InvalidCpkError, KeyRecoveryError, MissingAwbError, NoTracksError,
                    UnsupportedCodecError, UsmError, recover_one)

__all__ = ["remux", "recover_key", "Converter", "UsmError", "KeyRecoveryError",
           "decode_audio", "AudioStream", "AudioError", "InvalidCpkError", "MissingAwbError",
           "NoTracksError", "UnsupportedCodecError", "IncompatibleTracksError", "DecryptionError"]


def remux(data: bytes, key: int | None = None, audio_channel: int | None = 0,
          fragment_seconds: float = 1.0) -> Converter:
    """Return an iterator of MP4 bytes (header first, then one fragment per step).

    key=None: if the USM is encrypted, the key is recovered from the audio and exposed as .key.
    """
    return Converter(data, key, audio_channel, fragment_seconds)


def decode_audio(content: bytes, key: int = 0, chunk_size: int = 256 * 1024) -> AudioStream:
    """Decode the AWB bank of a .cpk.bytes file into one 16-bit PCM WAV, streamed in chunks.

    All tracks are concatenated in bank order. key=0 means "no key": encrypted audio raises
    DecryptionError, as does a wrong key. No key recovery is attempted.
    The result has content_type, length (bytes), duration (seconds), sample_rate, channels
    and tracks. Every error is a subclass of AudioError.
    """
    return AudioStream(content, key, chunk_size)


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
