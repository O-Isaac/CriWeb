"""CriWeb: CriWare USM -> browser-ready MP4, in memory and without ffmpeg."""
from ._core import Converter, KeyRecoveryError, UsmError, recover_one

__all__ = ["remux", "recover_key", "Converter", "UsmError", "KeyRecoveryError"]


def remux(data: bytes, key: int | None = None, audio_channel: int | None = 0,
          fragment_seconds: float = 1.0) -> Converter:
    """Return an iterator of MP4 bytes (header first, then one fragment per step).

    key=None: if the USM is encrypted, the key is recovered from the audio and exposed as .key.
    """
    return Converter(data, key, audio_channel, fragment_seconds)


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
