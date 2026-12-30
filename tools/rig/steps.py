# SPDX-License-Identifier: MIT
"""The steps a scenario is made of.

In a path, a body and an SQL text, `{name}` stands for a value an earlier step saved, and
`{user:<name>}` for the id of that user. `{provider}` is the origin of the fake provider. A step's
name is unique within its scenario.
"""

import dataclasses

JSON = "application/json"

# The secrets of the service routes, by the variable that sets each on both servers.
SECRETS = {
    f"{name}_SECRET": f"rig-{name.lower().replace('_', '-')}-0123456789abcdef0123456789abcdef"
    for name in (
        "INSIGHTS_EXPORT",
        "FACTS_EXPORT",
        "USER_ERASE",
        "GENOME_WRITE",
        "BYOC_CALLER",
        "SUPER",
        "ADMIN",
    )
}


@dataclasses.dataclass
class Http:
    """One request, on a connection of its own. The run fails when the response does not come to
    its end, unless `error` names the way it is meant to fail, such as `RemoteDisconnected`."""

    name: str
    method: str
    path: str
    body: object = None  # bytes and str are sent as they are, anything else as JSON.
    user: str | None = None  # Whose bearer token it carries.
    authorization: str | None = None  # The header as it is, for a request without a user.
    content_type: str | None = JSON
    save: dict[str, str] = dataclasses.field(default_factory=dict)  # Variable: response key.
    status: int | None = None  # The status it must have, when the scenario depends on it.
    # The types of the frames it must stream, repeats of one after another left out.
    frames: tuple[str, ...] | None = None
    error: str | None = None
    headers: dict[str, str] = dataclasses.field(default_factory=dict)  # Sent as they are.
    # A script that seeds rows half a second after the request was sent, for a server that holds
    # its answer until something happens.
    during: str | None = None


@dataclasses.dataclass
class Sql:
    """The one value a query gives, as text: saved, or checked against `want`. With neither, a
    script that seeds rows."""

    name: str
    query: str
    save: str | None = None
    want: str | None = None


@dataclasses.dataclass
class Settle:
    """Waits until the server has been idle for a moment, with no query and no transaction open,
    while every query in `until` gives true.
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
class Restart:
    """Ends the server and starts it again on the same database, with these environment variables
    and model sections beside those every scenario has. Without any it is the plain server, which
    the next scenario gets in any case."""

    name: str
    environment: dict[str, str] = dataclasses.field(default_factory=dict)
    sections: str = ""  # TOML, put after rig.toml.


@dataclasses.dataclass
class Command:
    """Runs a subcommand of the server's program on the scenario's database and waits for its end.
    What it prints is compared, the log aside, which is off. It has the model sections of
    `sections` alone, whatever the running server was started with."""

    name: str
    arguments: tuple[str, ...]
    sections: str = ""  # TOML, put after rig.toml.
    status: int = 0  # The status it must exit with.


@dataclasses.dataclass
class Within:
    """The time since the step `since` began is under `seconds`."""

    name: str
    since: str
    seconds: float


@dataclasses.dataclass
class Ticket:
    """The saved `ticket` is the one `secret` signs for `user` and the saved `key`. Both are random
    in every run, so the comparison masks them and this checks them."""

    name: str
    user: str
    secret: str
    key: str = "key"  # The names of the two variables.
    ticket: str = "ticket"
