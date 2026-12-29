# SPDX-License-Identifier: GPL-3.0-only
"""Rate and raster pairs for the broadcast generator and independent checks."""
from dataclasses import dataclass


@dataclass(frozen=True)
class TimingCase:
    rate: str
    raster: str = "1920x1080"
    drop: bool = False
    pixel_aspect: str = "1/1"
    frames: int = 7
    bottom_field_first: bool = False
    tracks: str = "pcm"
    timecode: bool = True
    trim: bool = False
    extended_headers: bool = False


TIMING = {
    "1": TimingCase("1", "320x180"),
    "12": TimingCase("12", "720x480", pixel_aspect="8/9"),
    "12.5": TimingCase("25/2", "720x576", pixel_aspect="16/15"),
    "15": TimingCase("15", "1280x720"),
    "23.976": TimingCase("24000/1001", "2048x858"),
    "24": TimingCase("24", "2048x1080", tracks="aac-captions"),
    "24-closed-captions": TimingCase("24", "640x360", tracks="c608"),
    "25-bff": TimingCase("25", "720x576", pixel_aspect="16/15", bottom_field_first=True),
    "29.97": TimingCase("30000/1001", "2560x1440"),
    "29.97-df": TimingCase("30000/1001", "1280x720", drop=True),
    "30": TimingCase("30", "3840x1600", timecode=False),
    "47.952": TimingCase("48000/1001", "4096x1716"),
    "48": TimingCase("48", "4096x2160", tracks="none"),
    "50": TimingCase("50", "3840x2160"),
    "59.94": TimingCase("60000/1001", "1080x1350"),
    "59.94-df": TimingCase("60000/1001", "1280x720", drop=True),
    "60": TimingCase("60", "1080x1920"),
    "71.928": TimingCase("72000/1001", "2160x3840", frames=3),
    "72": TimingCase("72", "1080x1080"),
    "75": TimingCase("75", "6144x3160", frames=3),
    "90": TimingCase("90", "7680x4320", frames=3),
    "95.904": TimingCase("96000/1001", "1440x810"),
    "96": TimingCase("96", "1280x720"),
    "100": TimingCase("100", "1280x720"),
    "119.88": TimingCase("120000/1001", "1280x720"),
    "119.88-df": TimingCase("120000/1001", "1280x720", drop=True),
    "120": TimingCase("120", "1280x720"),
    "150": TimingCase("150", "640x360"),
    "picture-only": TimingCase("24", "640x360", tracks="none", timecode=False),
    "leading-trim": TimingCase("24", "640x360", tracks="none", timecode=False, trim=True),
    "wide-timing": TimingCase("24", "640x360", extended_headers=True),
}
