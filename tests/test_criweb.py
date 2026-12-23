"""Builds sample USM files with CriCodecs, converts them and compares with ffmpeg."""
import array
import subprocess

import criweb
import pytest
from cricodecs import adx, hca, usm

KEY = 0x0030D9E8A1B2C3


def ff(*args):
    return subprocess.run(["ffmpeg", "-v", "error", "-y", *args], check=True, capture_output=True)


def framemd5(path):
    out = ff("-i", str(path), "-map", "0:v", "-f", "framemd5", "-").stdout.decode()
    return [line.split(",")[-1].strip() for line in out.splitlines() if not line.startswith("#")]


def pcm(path):
    return array.array("h", ff("-i", str(path), "-map", "0:a", "-f", "s16le", "-").stdout)


def make(tmp, video, audio, key, seconds=12):
    src = f"testsrc2=s=640x362:r=30000/1001:d={seconds}"
    clip = tmp / f"v.{video}"
    codec = ["-c:v", "libx264", "-bf", "3"] if video == "h264" else ["-c:v", "libvpx-vp9", "-b:v", "1M"]
    ff("-f", "lavfi", "-i", src, *codec, "-g", "45", "-pix_fmt", "yuv420p", str(clip))
    tracks, encoded = [], None
    if audio:
        ff("-f", "lavfi", "-i", f"sine=r=48000:d={seconds}", "-f", "lavfi", "-i",
           f"anoisesrc=r=48000:d={seconds}:a=0.2", "-filter_complex",
           "amix,aformat=channel_layouts=stereo", str(tmp / "a.wav"))
        wav = (tmp / "a.wav").read_bytes()
        encoded = hca.encode(wav, hca.HcaEncodeConfig()) if audio == "hca" \
            else adx.encode(wav, adx.AdxEncodeConfig())
        (tmp / f"a.{audio}").write_bytes(encoded)
        tracks = [usm.UsmMuxAudioTrack(str(tmp / f"a.{audio}"))]
    usm.mux(usm.UsmMuxConfig(str(clip), tracks, key=key), str(tmp / "m.usm"))
    return clip, encoded, (tmp / "m.usm").read_bytes()


def check(tmp, clip, encoded, audio, key, parts):
    out = tmp / "out.mp4"
    out.write_bytes(b"".join(parts))
    assert framemd5(out) == framemd5(clip)
    assert ff("-i", str(out), "-f", "null", "-").stderr == b""
    first = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "frame=pts_time",
         "-of", "csv=p=0", str(out)], check=True, capture_output=True, text=True).stdout.split()[0]
    assert float(first.rstrip(",")) == 0
    if audio:
        decoded = hca.decode(encoded, keycode=key or 0) if audio == "hca" else adx.decode(encoded)
        (tmp / "ref.wav").write_bytes(decoded)
        got, ref = pcm(out), pcm(tmp / "ref.wav")
        assert len(got) == len(ref)
        # another compiler may round HCA differently: at most 1 step
        assert max(abs(a - b) for a, b in zip(got, ref)) <= 1


CASES = [(v, a, k) for v in ("h264", "ivf") for a in ("hca", "adx") for k in (KEY, None)]


@pytest.mark.parametrize("video,audio,key", CASES + [("h264", None, None)])
def test_with_key(tmp_path, video, audio, key):
    clip, encoded, data = make(tmp_path, video, audio, key)
    parts = list(criweb.remux(data, key=key))
    assert len(parts) > 10
    check(tmp_path, clip, encoded, audio, key, parts)


@pytest.mark.parametrize("video,audio,key", CASES)
def test_without_key(tmp_path, video, audio, key):
    """Recovers the right key or says it cannot; never returns a different one."""
    clip, encoded, data = make(tmp_path, video, audio, key)
    try:
        result = criweb.remux(data)
    except criweb.KeyRecoveryError:
        assert key and audio == "adx", "only ADX may stay unverified"
        pytest.skip("ADX: key not verifiable for this sample")
    assert result.key == key
    check(tmp_path, clip, encoded, audio, key, result)


def test_errors(tmp_path):
    with pytest.raises(criweb.UsmError):
        criweb.remux(b"not a usm file" * 10)
    _, _, data = make(tmp_path, "h264", "hca", KEY, seconds=2)
    for broken in (data[:40], data[:3000]):
        with pytest.raises(criweb.UsmError):
            list(criweb.remux(broken, key=KEY))
