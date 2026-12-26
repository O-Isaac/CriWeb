"""CPK -> WAV tests. The CPK and AWB containers are built here; only tiny encoded tracks are stored.

The HCA fixtures are synthetic tones encrypted with the FGO JP key. To also check real game
files, put them in tests/fixtures/real/ (ignored by git).
"""
import array
import io
import math
import struct
import subprocess
import wave
from pathlib import Path

import criweb
import pytest

FIXTURES = Path(__file__).parent / "fixtures"
KEY = 38671029004661860


def fixture(name):
    return (FIXTURES / name).read_bytes()


def utf(name, columns, rows):
    """Minimal @UTF table. columns: [(name, type)] with type 4 = u32, 6 = u64, 10 = string."""
    strings = bytearray(b"<NULL>\0")

    def string(text):
        offset = len(strings)
        strings.extend(text.encode() + b"\0")
        return offset

    name_offset = string(name)
    schema = b"".join(struct.pack(">BI", 0x50 | kind, string(column)) for column, kind in columns)
    fmt = {4: ">I", 6: ">Q", 10: ">I"}
    packed = [b"".join(struct.pack(fmt[kind], string(value) if kind == 10 else value)
                       for value, (_, kind) in zip(row, columns)) for row in rows]
    width = len(packed[0])
    body_rows = b"".join(packed)
    rows_at = 24 + len(schema)
    strings_at = rows_at + len(body_rows)
    data_at = strings_at + len(strings)
    header = struct.pack(">HHIIIHHI", 1, rows_at, strings_at, data_at, name_offset,
                         len(columns), width, len(rows))
    body = header + schema + body_rows + bytes(strings)
    return b"@UTF" + struct.pack(">I", len(body)) + body


def chunk(magic, table):
    return magic + struct.pack("<IQ", 0xFF, len(table)) + table


def make_cpk(files):
    """files: [(name, bytes)] stored uncompressed, 2048-byte aligned."""
    toc_at, content_at = 0x800, 0x1000
    content, rows = bytearray(), []
    for index, (name, data) in enumerate(files):
        rows.append(("", name, len(data), len(data), content_at + len(content) - toc_at, index))
        content += data + bytes(-len(data) % 2048)
    toc = chunk(b"TOC ", utf("CpkTocInfo", [("DirName", 10), ("FileName", 10), ("FileSize", 4),
                                             ("ExtractSize", 4), ("FileOffset", 6), ("ID", 4)], rows))
    header = chunk(b"CPK ", utf("CpkHeader",
                                [("ContentOffset", 6), ("ContentSize", 6), ("TocOffset", 6),
                                 ("TocSize", 6), ("Files", 4), ("Align", 4)],
                                [(content_at, len(content), toc_at, len(toc), len(files), 2048)]))
    assert len(header) <= toc_at and len(toc) <= content_at - toc_at
    return header.ljust(toc_at, b"\0") + toc.ljust(content_at - toc_at, b"\0") + bytes(content)


def make_awb(tracks, subkey=0):
    count, align = len(tracks), 32
    position = 16 + 2 * count + 4 * (count + 1)
    offsets, body = [], bytearray()
    for track in tracks:
        offsets.append(position + len(body))
        body += bytes(-(position + len(body)) % align) + track
    offsets.append(position + len(body))
    header = b"AFS2" + struct.pack("<BBHIHH", 2, 4, 2, count, align, subkey)
    ids = b"".join(struct.pack("<H", i) for i in range(count))
    return header + ids + b"".join(struct.pack("<I", o) for o in offsets) + bytes(body)


def bank(*tracks):
    return make_cpk([("BANK.acb", b"@UTF" + bytes(60)), ("BANK.awb", make_awb(tracks))])


def read_wav(data):
    assert data[:4] == b"RIFF" and data[8:12] == b"WAVE"
    assert struct.unpack_from("<I", data, 4)[0] == len(data) - 8
    assert data.count(b"fmt ") == 1 and data[36:40] == b"data"
    assert struct.unpack_from("<I", data, 40)[0] == len(data) - 44
    with wave.open(io.BytesIO(data)) as w:
        assert w.getsampwidth() == 2
        return w.getnchannels(), w.getframerate(), array.array("h", w.readframes(w.getnframes()))


def decode_pcm(data):
    result = subprocess.run(["ffmpeg", "-v", "error", "-i", "pipe:0", "-map", "0:a", "-f", "s16le", "-"],
                            input=data, check=True, capture_output=True)
    assert result.stderr == b""
    return array.array("h", result.stdout)


def trim_aac_pcm(pcm, channels, expected):
    """Drop trailing AAC frame padding some ffmpeg versions emit despite the edit list."""
    assert len(pcm) >= expected * channels
    assert len(pcm) % channels == 0
    assert len(pcm) - expected * channels < 1024 * channels
    return pcm[:expected * channels]


def probe(data, entries):
    result = subprocess.run(["ffprobe", "-v", "error", "-show_entries", entries, "-of", "default=nw=1",
                             "pipe:0"], input=data, check=True, capture_output=True)
    assert result.stderr == b""
    lines = result.stdout.decode().splitlines()
    return dict(line.split("=", 1) for line in lines if "=" in line)


def tone_match(samples, rate, freq):
    """Fraction of the signal amplitude found at the expected frequency (0..1)."""
    step = 2 * math.pi * freq / rate
    re = sum(s * math.cos(i * step) for i, s in enumerate(samples))
    im = sum(s * math.sin(i * step) for i, s in enumerate(samples))
    energy = sum(s * s for s in samples)
    return math.sqrt(2 * (re * re + im * im) / (len(samples) * energy))


def test_single_stereo_track():
    audio = criweb.decode_audio(bank(fixture("stereo.hca")), key=KEY)
    assert audio.content_type == "audio/mp4"
    assert audio.format == "m4a" and audio.bitrate == 128000
    data = b"".join(audio)
    assert audio.length == len(data)
    pcm = trim_aac_pcm(decode_pcm(data), 2, 22050)
    assert (audio.channels, audio.sample_rate) == (2, 44100)
    assert audio.duration == pytest.approx(0.5)
    assert len(pcm) == 22050 * 2
    assert tone_match(pcm[0::2], 44100, 330) > 0.95
    info = probe(data, "format=duration,format_name:stream=codec_name,profile,sample_rate,channels")
    assert (info["codec_name"], info["profile"]) == ("aac", "LC")
    assert (info["sample_rate"], info["channels"]) == ("44100", "2")
    assert float(info["duration"]) == pytest.approx(0.5)


def test_tracks_are_concatenated_in_order():
    content = bank(fixture("mono_a.hca"), fixture("mono_b.hca"), fixture("mono.adx"))
    audio = criweb.decode_audio(content, key=KEY)
    assert audio.tracks == 3 and audio.bitrate == 64000
    pcm = trim_aac_pcm(decode_pcm(b"".join(audio)), 1, 57330)
    assert (audio.channels, audio.sample_rate) == (1, 44100)
    assert audio.duration == pytest.approx(1.3)
    assert len(pcm) == 57330
    first, second, third = pcm[:26460], pcm[26460:44100], pcm[44100:]
    assert tone_match(first, 44100, 440) > 0.95
    assert tone_match(second, 44100, 880) > 0.95
    assert tone_match(third, 44100, 550) > 0.95


def test_wav_legacy_format():
    audio = criweb.decode_audio(bank(fixture("stereo.hca")), key=KEY, format="wav")
    assert audio.content_type == "audio/wav" and audio.format == "wav"
    assert audio.bitrate == 0 and audio.length > 44
    data = b"".join(audio)
    assert audio.length == len(data)
    channels, rate, pcm = read_wav(data)
    assert (channels, rate, audio.channels, audio.sample_rate) == (2, 44100, 2, 44100)
    assert audio.duration == pytest.approx(0.5) and len(pcm) == 22050 * 2
    assert tone_match(pcm[0::2], rate, 330) > 0.95


def test_m4a_is_much_smaller_than_wav():
    content = bank(fixture("stereo.hca"))
    m4a = b"".join(criweb.decode_audio(content, key=KEY))
    wav = b"".join(criweb.decode_audio(content, key=KEY, format="wav"))
    assert len(m4a) < len(wav) // 4


def test_bitrate_and_format_alias():
    content = bank(fixture("stereo.hca"))
    audio = criweb.decode_audio(content, key=KEY, format="AAC", bitrate=64000)
    assert audio.content_type == "audio/mp4" and audio.format == "m4a"
    assert audio.bitrate == 64000
    data = b"".join(audio)
    low = criweb.decode_audio(content, key=KEY, bitrate=64000)
    assert low.bitrate == 64000
    default = criweb.decode_audio(content, key=KEY)
    assert default.bitrate == 128000
    assert len(b"".join(default)) > len(b"".join(low))
    pcm = trim_aac_pcm(decode_pcm(data), 2, 22050)
    assert len(pcm) == 22050 * 2
    assert tone_match(pcm[0::2], 44100, 330) > 0.9


@pytest.mark.parametrize("options", [
    {"format": "ogg"},
    {"bitrate": 100},
    {"bitrate": 10_000_000},
    {"chunk_size": 43},
])
def test_invalid_options(options):
    with pytest.raises(ValueError):
        criweb.decode_audio(bank(fixture("mono_a.hca")), key=KEY, **options)


@pytest.mark.parametrize("format", ["m4a", "wav"])
@pytest.mark.parametrize("size", [44, 45, 1000, 4096, 256 * 1024])
def test_chunk_size_does_not_change_output(format, size):
    content = bank(fixture("mono_a.hca"), fixture("mono_b.hca"))
    expected = b"".join(criweb.decode_audio(content, key=KEY, format=format))
    chunks = list(criweb.decode_audio(content, key=KEY, format=format, chunk_size=size))
    assert all(0 < len(c) <= size for c in chunks)
    assert b"".join(chunks) == expected


def test_exhausted_stream_stays_exhausted():
    audio = criweb.decode_audio(bank(fixture("mono_b.hca")), key=KEY)
    list(audio)
    assert list(audio) == []
    assert audio.length > 44 and audio.tracks == 1


def test_compressed_cpk_entry():
    audio = criweb.decode_audio(fixture("compressed.cpk"), key=KEY)
    assert audio.content_type == "audio/mp4"
    assert (audio.channels, audio.sample_rate) == (1, 44100)
    assert len(decode_pcm(b"".join(audio))) > 0


@pytest.mark.parametrize("key", [0, 1, 12345, KEY + 1, KEY - 1000])
def test_wrong_or_missing_key(key):
    with pytest.raises(criweb.DecryptionError):
        criweb.decode_audio(bank(fixture("mono_a.hca")), key=key)


@pytest.mark.parametrize("content,error", [
    (b"", criweb.InvalidCpkError),
    (b"RIFF" + bytes(100), criweb.InvalidCpkError),
    (b"CPK " + bytes(100), criweb.InvalidCpkError),
    (make_cpk([("BANK.acb", b"@UTF" + bytes(60))]), criweb.MissingAwbError),
    (make_cpk([("BANK.awb", make_awb([]))]), criweb.NoTracksError),
    (make_cpk([("BANK.awb", b"nothing here")]), criweb.NoTracksError),
    (bank(b"OggS" + bytes(100)), criweb.UnsupportedCodecError),
])
def test_invalid_input(content, error):
    with pytest.raises(error):
        criweb.decode_audio(content, key=KEY)


def test_incompatible_tracks():
    with pytest.raises(criweb.IncompatibleTracksError):
        criweb.decode_audio(bank(fixture("mono_a.hca"), fixture("stereo.hca")), key=KEY)


def test_damaged_input_raises_typed_errors():
    good = bank(fixture("mono_a.hca"))
    damaged = [good[:n] for n in range(0, len(good), 97)]
    for position in [*range(0, 200), *range(0x800, 0x900), *range(0x1800, 0x1900)]:
        damaged.append(good[:position] + b"\xff" + good[position + 1:])
    for content in damaged:
        try:
            b"".join(criweb.decode_audio(content, key=KEY))
        except criweb.AudioError:
            pass


REAL = {
    "BGM_BATTLE_46.cpk.bytes": (2, 94.16, 1),
    "ChrVoice_100100.cpk.bytes": (1, 147.52, 30),
}


@pytest.mark.parametrize("name", REAL)
def test_real_game_file(name):
    path = FIXTURES / "real" / name
    if not path.exists():
        pytest.skip(f"put {name} in tests/fixtures/real/ to run this")
    channels, seconds, tracks = REAL[name]
    audio = criweb.decode_audio(path.read_bytes(), key=KEY)
    assert audio.content_type == "audio/mp4"
    pcm = decode_pcm(b"".join(audio))
    assert (audio.channels, audio.sample_rate, audio.tracks) == (channels, 44100, tracks)
    assert audio.duration == pytest.approx(seconds, abs=0.1)
    assert max(map(abs, pcm)) > 1000
