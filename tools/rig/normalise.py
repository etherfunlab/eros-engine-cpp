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

Window = tuple[float, float]  # Seconds since the epoch, both ends included.

_CROCKFORD = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
_IDS = re.compile(
    r"(?<![0-9A-Za-z-])(?:"
    r"(?P<uuid>[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})"
    rf"|(?P<ulid>[0-7][{_CROCKFORD}]{{25}})"
    r"|(?P<generation>fake-gen-[0-9a-f]{16})"
    r")(?![0-9A-Za-z-])"
)


class Names:
    """Names for ids, given by the order of first appearance within a place.

    A ULID and the UUID of the same 128 bits are one id: the engine stores a message under the
    UUID of the ULID it sent in the frames. Counting per place keeps one extra id in one place
    from renaming every id after it.
    """

    def __init__(self) -> None:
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
            if key not in self._names:
                self._counts[place] = self._counts.get(place, 0) + 1
                self._names[key] = f"{place}#{self._counts[place]}"
            return f"<{match.lastgroup} {self._names[key]}>"

        return _IDS.sub(name, text)

    def mask(self, text: str) -> str:
        """`text` with named ids replaced by their names and the others by `?`."""

        def name(match: re.Match) -> str:
            known = self._names.get(self._key(match.lastgroup, match.group()), "?")
            return f"<{match.lastgroup} {known}>"

        return _IDS.sub(name, text)


_TIMESTAMP = re.compile(
    r"(?<![0-9-])(\d{4}-\d\d-\d\d)([T ])(\d\d:\d\d:\d\d)(\.\d+)?(Z|[+-]\d\d(?::\d\d)?)(?![0-9:])"
)


def timestamps(text: str, window: Window) -> str:
    """Replaces a timestamp with a zone, in Postgres's text form or in RFC 3339, whose instant
    lies in the window. The form stays: the separator when it is a `T`, and the zone."""

    def replace(match: re.Match) -> str:
        date, separator, clock, fraction, zone = match.groups()
        digits = len(fraction) - 1 if fraction else 0
        if separator == "T" and digits not in (0, 3, 6, 9):
            return match.group()
        offset = "+00:00" if zone == "Z" else zone if ":" in zone else zone + ":00"
        try:
            instant = datetime.datetime.fromisoformat(f"{date}T{clock}{offset}").timestamp()
        except ValueError:
            return match.group()
        instant += float("0" + fraction) if fraction else 0
        if not window[0] <= instant <= window[1]:
            return match.group()
        return f"<time {separator.strip()}{zone}>"

    return _TIMESTAMP.sub(replace, text)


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


_NOW = re.compile("(?<=现在你当地时间是 )([^。]*)(?=。这是你唯一的时间基准)")
_WEEKDAYS = "一二三四五六日"


def _day_part(hour: int) -> str:
    if 5 <= hour <= 7:
        return "清晨"
    if 8 <= hour <= 17:
        return "白天"
    return "傍晚" if 18 <= hour <= 22 else "深夜"


def now_line(text: str, zone: str, window: Window) -> str:
    """Replaces the local time of the prompt's `[now]` line where it is one of the window's
    minutes in `zone`, rendered in upstream's format."""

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


def identity(text: str) -> str:
    """The body of `/healthz` without the two fields in which the servers name themselves."""
    text = re.sub(r'"service":"eros-engine(-cpp)?"', '"service":"<service>"', text)
    return re.sub(r'"version":"\d+\.\d+\.\d+(-[0-9a-z.]+)?"', '"version":"<version>"', text)
