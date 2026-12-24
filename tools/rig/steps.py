# SPDX-License-Identifier: MIT
"""The steps a scenario is made of.

In a path, a body and an SQL text, `{name}` stands for a value an earlier step saved, and
`{user:<name>}` for the id of that user. A step's name is unique within its scenario.
"""

import dataclasses

JSON = "application/json"


@dataclasses.dataclass
class Http:
    """One request, on a connection of its own."""

    name: str
    method: str
    path: str
    body: object = None  # bytes and str are sent as they are, anything else as JSON.
    user: str | None = None  # Whose bearer token it carries.
    content_type: str | None = JSON
    save: dict[str, str] = dataclasses.field(default_factory=dict)  # Variable: response key.


@dataclasses.dataclass
class Sql:
    """The one value a query gives, as text: saved, or checked against `want`."""

    name: str
    query: str
    save: str | None = None
    want: str | None = None


@dataclasses.dataclass
class Settle:
    """Waits until every query in `until` gives true and the server has been idle for a moment.
    It closes a segment: the provider calls since the last one are compared as one set."""

    name: str
    until: tuple[str, ...] = ()


@dataclasses.dataclass
class Calls:
    """How many provider calls of the segment just closed hold each text in path or body. The
    empty text counts them all."""

    name: str
    want: dict[str, int]


@dataclasses.dataclass
class Within:
    """The time since the step `since` began is under `seconds`."""

    name: str
    since: str
    seconds: float
