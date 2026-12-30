# SPDX-License-Identifier: MIT
"""What the differential rig takes out of a run before it compares two of them.

Each function replaces one thing that differs between two runs of the same server, and only where
it has the form and the value such a run can give it. Anything else stays as it is and shows up
as a difference. README.md lists the reasons.
"""

import datetime
import email.utils
import itertools
import re
import zoneinfo
from collections.abc import Iterable

Window = tuple[float, float]  # Seconds since the epoch, both ends included.
Windows = list[tuple[str, Window]]  # The segments of a run, one after the other, by name.

_CROCKFORD = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
_IDS = re.compile(
    r"(?<![0-9A-Za-z-])(?:"
    r"(?P<uuid>[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})"
    rf"|(?P<ulid>[0-7][{_CROCKFORD}]{{25}})"
    r"|(?P<generation>fake-gen-[0-9a-f]{16}|byok-[0-9a-f]{32})"
    r")(?![0-9A-Za-z-])"
)


def uuids(text: str) -> set[str]:
    return {match.group() for match in _IDS.finditer(text) if match.lastgroup == "uuid"}


class Names:
    """Names for ids, given by the order of first appearance within a place. The `fixed` UUIDs
    are the scenarios' own, the same in every run, and stay as they are.

    A ULID and the UUID of the same 128 bits are one id: the engine stores a message under the
    UUID of the ULID it sent in the frames. Counting per place keeps one extra id in one place
    from renaming every id after it.
    """

    def __init__(self, fixed: Iterable[str] = ()) -> None:
        self._fixed = {self._key("uuid", text) for text in fixed}
        self._names: dict[int | str, str] = {}
        self._counts: dict[str, int] = {}

    @staticmethod
    def _key(kind: str, text: str) -> int | str:
        if kind == "uuid":
            return int(text.replace("-", ""), 16)
        if kind == "ulid":
            value = 0
            for char in text:
                value = value << 5 | _CROCKFORD.index(char)
            return value
        return text

    def apply(self, text: str, place: str) -> str:
        """`text` with every id replaced by its name; an id met for the first time is named
        after `place`."""

        def name(match: re.Match) -> str:
            key = self._key(match.lastgroup, match.group())
            if key in self._fixed:
                return match.group()
            if key not in self._names:
                self._counts[place] = self._counts.get(place, 0) + 1
                self._names[key] = f"{place}#{self._counts[place]}"
            return f"<{match.lastgroup} {self._names[key]}>"

        return _IDS.sub(name, text)

    def mask(self, text: str) -> str:
        """`text` with named ids replaced by their names and the others by `?`."""

        def name(match: re.Match) -> str:
            key = self._key(match.lastgroup, match.group())
            if key in self._fixed:
                return match.group()
            return f"<{match.lastgroup} {self._names.get(key, '?')}>"

        return _IDS.sub(name, text)


_TIMESTAMP = re.compile(
    r"(?<![0-9-])(\d{4}-\d\d-\d\d)([T ])(\d\d:\d\d:\d\d)(\.\d+)?(Z|[+-]\d\d(?::\d\d)?)(?![0-9:])"
)


def _digits(match: re.Match) -> int:
    return len(match.group(4) or ".") - 1


def _instant(match: re.Match, windows: Windows, trimmed: bool) -> tuple[int, str] | None:
    """The nanoseconds since the epoch of a timestamp and the name of the window it lies in, None
    when it lies in none."""
    date, separator, clock, fraction, zone = match.groups()
    digits = _digits(match)
    if digits > 9:
        return None
    if separator == "T" and digits not in (0, 3, 6, 9) and not (trimmed and digits < 6):
        return None
    offset = "+00:00" if zone == "Z" else zone if ":" in zone else zone + ":00"
    try:
        seconds = int(datetime.datetime.fromisoformat(f"{date}T{clock}{offset}").timestamp())
    except ValueError:
        return None
    instant = seconds * 10**9 + int((fraction or ".")[1:].ljust(9, "0"))
    for name, window in windows:
        if window[0] <= instant / 10**9 <= window[1]:
            return instant, name
    return None


def instants(text: str, windows: Windows, trimmed: bool = False) -> list[tuple[int, int]]:
    """The timestamps `timestamps` replaces, each as its nanoseconds since the epoch and the
    digits of its fraction."""
    found = (
        (_instant(match, windows, trimmed), _digits(match)) for match in _TIMESTAMP.finditer(text)
    )
    return [(place[0], digits) for place, digits in found if place is not None]


def ranks(found: Iterable[int]) -> dict[int, int]:
    """The place of each instant in their order, from 1; equal instants share one."""
    return {instant: place for place, instant in enumerate(sorted(set(found)), 1)}


def timestamps(
    text: str,
    windows: Windows,
    places: dict[int, int] | None = None,
    digits: int | None = None,
    trimmed: bool = False,
) -> str:
    """Replaces a timestamp with a zone, in Postgres's text form or in RFC 3339, whose instant
    lies in one of the windows. What stays is the window's name, the time's place among those of
    `places` (by default those of the text), the form (the separator when it is a `T`, and the
    zone) and the unit its fraction goes down to: that of `digits`, by default its own. An
    RFC 3339 fraction has 0, 3, 6 or 9 digits, or with `trimmed` any number up to 6, as Postgres
    writes a time into a JSON value."""
    if places is None:
        places = ranks(instant for instant, _ in instants(text, windows, trimmed))

    def replace(match: re.Match) -> str:
        found = _instant(match, windows, trimmed)
        if found is None:
            return match.group()
        instant, name = found
        unit = ("s", "ms", "µs", "ns")[((_digits(match) if digits is None else digits) + 2) // 3]
        return f"<time {places[instant]} {match.group(2).strip()}{match.group(5)} {unit} {name}>"

    return _TIMESTAMP.sub(replace, text)


_DATE = re.compile(
    r'(?P<head>"activity":\{[^{}]*"duration":"(?P<duration>short|mid)"[^{}]*'
    r'"started_at":"(?P<start>[^"]*)","ends_at":")(?P<end>[^"]*)(?=")'
)
_DATE_HOURS = {"short": 1, "mid": 4}


def date_end(text: str) -> str:
    """Replaces the end of the date a `final` frame opens, when it is the hours of its duration
    after the start and written as the start is."""

    def replace(match: re.Match) -> str:
        hours = _DATE_HOURS[match["duration"]]
        try:
            began = datetime.datetime.fromisoformat(match["start"])
            ended = datetime.datetime.fromisoformat(match["end"])
        except ValueError:
            return match.group()
        alike = len(match["start"]) == len(match["end"])
        if not alike or ended - began != datetime.timedelta(hours=hours):
            return match.group()
        return f"{match['head']}<{hours} h after the start>"

    return _DATE.sub(replace, text)


def http_date(text: str, window: Window) -> str:
    """A `date` header that is a well-formed IMF-fixdate of the window."""
    try:
        instant = email.utils.parsedate_to_datetime(text).timestamp()
    except (TypeError, ValueError):
        return text
    if email.utils.formatdate(instant, usegmt=True) != text:
        return text
    # The header is cached and cut to whole seconds.
    return "<date>" if window[0] - 1 <= instant <= window[1] else text


_NOW = re.compile(
    "(?<=现在你当地时间是 )[^。]*(?=。这是你唯一的时间基准)"
    # The scene calls and the wardrobe's, as a request body and as their audit row hold it.
    r"|(?<=\[此刻时间\]\\n)[^\\]*(?=\\n\\n\[)"
    '|(?<="time": ")[^"]*(?=")'
    '|(?<="now": ")[^"]*(?=")'
)
_WEEKDAYS = "一二三四五六日"


def _day_part(hour: int) -> str:
    if 5 <= hour <= 7:
        return "清晨"
    if 8 <= hour <= 17:
        return "白天"
    return "傍晚" if 18 <= hour <= 22 else "深夜"


def now_line(text: str, zone: str, window: Window) -> str:
    """Replaces the local time of the prompt's `[now]` line, and of the scene and wardrobe calls,
    where it is one of the window's minutes in `zone`, rendered in upstream's format."""

    def replace(match: re.Match) -> str:
        tz = zoneinfo.ZoneInfo(zone)
        for minute in range(int(window[0] // 60), int(window[1] // 60) + 1):
            local = datetime.datetime.fromtimestamp(minute * 60, tz)
            rendered = (
                f"{local:%Y-%m-%d}（周{_WEEKDAYS[local.weekday()]}）{local:%H:%M}，"
                f"{_day_part(local.hour)}"
            )
            if match.group() == rendered:
                return "<now>"
        return match.group()

    return _NOW.sub(replace, text)


_STAMP = re.compile(r"(?<=\[#)(\d+) (\d{4}-\d\d-\d\d \d\d:\d\d)(?=\] )")


def row_stamps(text: str, zone: str, window: Window) -> str:
    """Replaces the local time of a numbered row in a relationship scan's transcript,
    `[#3 2026-12-25 08:05] `, where it is one of the window's minutes in `zone`."""

    def replace(match: re.Match) -> str:
        minutes = range(int(window[0] // 60), int(window[1] // 60) + 1)
        tz = zoneinfo.ZoneInfo(zone)
        local = (datetime.datetime.fromtimestamp(minute * 60, tz) for minute in minutes)
        if match.group(2) in {f"{at:%Y-%m-%d %H:%M}" for at in local}:
            return f"{match.group(1)} <minute>"
        return match.group()

    return _STAMP.sub(replace, text)


# The nudge block as a request body holds it: a JSON string with its line breaks escaped.
_AFTER_NUDGES = "\\n\\n---\\n[iron_rules"
_NUDGE_HEADER = "\\n\\n[this_turn]（这一轮自然融入，别刻意）"
_NUDGES = (
    "给对方「小小有成就感」的反应，留余地",
    "主动分享一个自己的生活片段",
    "抛一个开放性问题，别问得刻意",
)
_NUDGE_BLOCKS = [
    _NUDGE_HEADER + "".join(f"\\n- {line}" for line in lines)
    for count in (1, 2, 3)
    for lines in itertools.combinations(_NUDGES, count)
]


def nudges(text: str) -> str:
    """Puts `<nudges>` where the prompt has one of the eight renderings the nudge dice allow:
    the `[this_turn]` block with one to three lines in their order, or no block at all."""
    before, rules, after = text.partition(_AFTER_NUDGES)
    if not rules:
        return text
    for block in _NUDGE_BLOCKS:
        if before.endswith(block):
            return before.removesuffix(block) + "<nudges>" + rules + after
    if "[this_turn]" in before:
        return text
    return before + "<nudges>" + rules + after


def sse_frames(body: bytes) -> list[str]:
    """The events of a server-sent event stream as text, without the `: ping` comments. Bytes
    after the last blank line are kept and marked."""
    *events, rest = body.decode("utf-8", "backslashreplace").split("\n\n")
    if rest:
        events.append(rest + "<no blank line>")
    return [event for event in events if event != ": ping"]


_BYOC_ISSUED = re.compile(r'\{"key":"[\w-]{43}","ticket":"[\w-]{43}"\}', re.ASCII)
_BYOC_KEY = re.compile(r"\\x[0-9a-f]{64}")


def byoc_issued(text: str) -> str:
    """The body of a BYOC `init`, whose key is random and whose ticket follows from the key."""
    if not _BYOC_ISSUED.fullmatch(text):
        return text
    return '{"key":"<byoc key>","ticket":"<byoc ticket>"}'


def byoc_key(cell: str) -> str:
    """A cell of `persona_instances.byoc_key`: 32 bytes in Postgres's text form."""
    return "<byoc key>" if _BYOC_KEY.fullmatch(cell) else cell


def identity(text: str) -> str:
    """The body of `/healthz` without the two fields in which the servers name themselves."""
    text = re.sub(r'"service":"eros-engine(-cpp)?"', '"service":"<service>"', text)
    return re.sub(r'"version":"\d+\.\d+\.\d+(-[0-9a-z.]+)?"', '"version":"<version>"', text)


def program(text: str) -> str:
    """What a subcommand printed without the program's own name in its usage line."""
    return re.sub(r"(?m)^usage: eros-engine(-cpp)? ", "usage: <program> ", text)
