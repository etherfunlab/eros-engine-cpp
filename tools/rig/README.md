# The differential rig

The rig runs the same scenarios against this port's server and against upstream's published image, and compares everything a client, the model provider and the database saw. A difference is a bug in the port unless the design lists it.

## Running it

```
DATABASE_URL=postgres://…/postgres tools/rig/run.sh <cpp-binary> <image>
DATABASE_URL=postgres://…/postgres tools/rig/run.sh <cpp-binary> --cpp-only
```

- The first form is the comparison, and CI runs it: `differential` with the release build, `differential-asan` with AddressSanitizer and UndefinedBehaviorSanitizer. It needs Docker on Linux, because the container shares the host's network.
- The second form runs the C++ server twice and compares it with itself. It needs no Docker, and it shows that the scenarios complete and that the normalisation holds. It says nothing about upstream.
- Both need Python 3.11 or later, `psql` (or `PSQL`, a command line), and a Postgres server with pgvector on which the user may create databases. Each half works in a database of its own, `rig_<8 hex digits>`, and drops it.
- `RIG_OUT` names a directory for the results. Without it they go to a temporary directory that is kept only when the run fails.
- A run that would straddle a midnight waits for it to pass, because rows and prompts hold dates.

Each half starts its own fake provider (`tools/fake-provider`, with `--turn`), migrates and seeds its database with its own server, starts `serve` with `rig.toml`, and takes the server through every scenario.

## Reading the output

`compare.py` prints one section for each category that differs, at most 20 differences in each, with both sides around the first differing character:

```
=== provider
--- text_reply/recalling_settled
    first difference at character 1893
    cpp      | …"top_p":0.9,"reasoning":{"enabled":false}}
    upstream | …"reasoning":{"enabled":false},"top_p":0.9}
DIFFERENT: provider (1)
```

| Category | What is compared |
|---|---|
| `expectations` | What each scenario requires of a server by itself: responses that come to their end, rows written, provider calls made, background work finished. Two servers that both do nothing fail here |
| `http` | Status, headers as a set, and body of every exchange |
| `commands` | The exit status, standard output and standard error of every subcommand a scenario runs, with the log off |
| `frames` | The server-sent events of every streamed answer, in order |
| `provider` | Every request to the provider, headers and raw body, as a set per segment: a segment ends when the server has settled, and the last one when it has stopped |
| `tables` | Every row of every table, each cell in Postgres's text form, and for each column of times the order of the rows by it (`rows by sent_at: 2 < 1`; the numbers count the rows of the table in `normalised/tables.txt`). The order is compared once the rows are alike |

Fix `expectations` first: a step that did not happen shows up in the other categories too.

The results directory holds `cpp` and `upstream` (or `cpp-again`). Each has the raw results (`exchanges.jsonl`, `commands.jsonl`, `provider.jsonl`, `tables.json`, `server.log`, `model_config.toml` of the last start, `meta.json`) and `normalised/`, one text file per category as it was compared, so `diff -r cpp/normalised upstream/normalised` shows everything. CI uploads the directory when the job fails.

## Adding a scenario

A scenario is a module in `scenarios/` with these names:

- `ZONE`: the time zone of the persona's clock, which the prompt's `[now]` line reads;
- `STEPS`: a list of the steps in `steps.py`;
- `RULES`, if it writes answers of the model provider itself: a list of them, as `fake_provider.py` describes them; `answers.py` makes the usual ones. They come before the provider's own. The rules of all scenarios are one script (`provider.script.json` in the results), so name the model of a rule after the scenario, or a text that only its call holds.

Add the module to `SCENARIOS` in `driver.py`; the driver knows nothing else about it. The scenarios run in that order on one database, so each takes users of its own. In a path, a JSON body or an SQL text, `{name}` is a value an earlier step saved, `{user:<name>}` that user's id, and `{provider}` the origin of the fake provider.

- An exchange that fails, or whose response has not ended after two minutes, fails the run. If that is what the step is for, name it in `error`.
- Give a request whose answer the scenario depends on its `status`, and a stream its `frames`. Two servers that both refuse it are alike.
- End every turn with a `Settle` that names the rows the turn has to write. Background calls to the provider are only complete after it.
- Follow it with `Calls` and `Sql` checks that the turn did its work.
- Put a `Within` of 60 seconds around the turns of one session: affinity decays by the whole minute.
- Give two turns different texts, or their generation ids are the same.
- Give a seeded row a fixed time, not one counted from `now()`: a time outside the run is compared as it is.
- To have something happen while a server holds its answer, give the request the SQL in `during`. A `Within` then shows that the answer came before the limit of the wait.
- Affinity decays by the minute, and the two servers read a seeded row minutes apart. Give such a row an `updated_at` ahead of the clock, or one so old that nothing is left to decay.
- `SECRETS` in `steps.py` holds the secret of every service route, set on both servers. Send one with `headers`.
- The feeds of `/svc/v1` show the rows of every scenario. Those of `service_feeds` lie in 1980 and in 2100, so a page that starts at either end holds them alone.

`rig.toml` has the model sections of a plain turn, and every sweeper is off. A scenario about other work starts the server again with a `Restart` that names the environment variables and the model sections it adds. The next scenario gets the plain server back.

A `Command` runs a subcommand of the program beside the running server, with the model sections it names and no others, and must exit with its `status`.

- Seed the rows of a sweeper before the `Restart`: its first tick comes at once, so one start is one pass.
- A sweeper takes every row that is due, whichever scenario left it. In `SCENARIOS` such a scenario comes before those that leave rows of its kind.
- With a batch of one, users are taken in the order of the sweeper's query, and the order of what it writes can be compared.
- To take the relationships of the dreaming sweeper in a fixed order, make them due one by one, each after the last has settled.
- When the number of rounds depends on time, delete the rows of all but the last once the plain server runs.
- The world's sweepers take the model sections and the switches of `world_sections.py`. Delete the enrolments at the end: an enrolled owner is due in every later pass.

## Many clients at once

```
cmake --preset tsan && cmake --build --preset tsan --target eros-engine-cpp
DATABASE_URL=postgres://…/postgres tools/rig/stress.py <results> build/tsan/server/eros-engine-cpp
```

`stress.py` compares nothing. It lets many clients loose on one server built with ThreadSanitizer, with every sweeper on: turns that stream, bursts, clients that leave midway, one message id sent several times at once, turns on the user's own provider over TLS, reads, groups, deletions, and the erasure of a user whose turns run. It fails on a report of a sanitiser, a server that ends or a task that panics, a request without a definite end or with a status it should not have, and a turn that never ends. It needs Linux on x86-64 and four CPUs, since the server runs a thread for each. `--seconds` and `--clients` set how much it does.

It ends with what was done, by action, status and last frame, then `PROBLEM` lines and the first `REPORT` of each kind. The results directory holds the server's log with all of them. A report that is no race of this program goes into `tools/tsan/suppressions.txt` with its reason.

## What is normalised

`normalise.py` and `compare.py` replace a value only where it has the form and the range that a second run of the same server could give it. Anything else stays and is reported.

| What | Becomes | Why |
|---|---|---|
| UUIDs, ULIDs, generation ids, but not the UUIDs in a scenario's steps and its users' ids | Their place of first appearance and a number, such as `<uuid text_reply/recalling_start#1>` | Random, as is the generation id an engine mints for a call of the user's own provider, or a hash of a prompt that holds the time. A ULID and the UUID of the same bits get one name, so a frame's message id must be the id of the stored row |
| Timestamps with a zone, within the run | `<time 2 +00 µs text_reply/recalling_settled>`: the place among the times of the row or the text, the separator when it is a `T`, the zone, the unit the fraction goes down to, and the segment it lies in (`setup` before the first) | The clock. A time outside the run, or an RFC 3339 fraction that is not 0, 3, 6 or 9 digits, stays; in a table it may have any number up to 6, since Postgres writes no trailing zeros into JSON either. In a table the unit is that of the column's finest time, because one time in a thousand happens to end in zeros; a column with a single time, or a time in a response, can differ for that reason alone, so up to 8 such texts and rows of a run that differ only in units are passed over and named |
| `date` header | `<date>` | The clock; only when well formed and within the exchange |
| `[now]` time | `<now>` | The clock; only a minute of the segment, in the scenario's zone and upstream's format |
| Local time of a row in a scan's transcript, `[#3 2026-12-25 08:05]` | `[#3 <minute>]` | The clock; only a minute of the segment, in the scenario's zone |
| `[this_turn]` block | `<nudges>` | Dice. Only the eight renderings they allow, no block being one of them |
| `: ping` comments and chunk boundaries | Nothing | Timing |
| `service` and `version` of `/healthz` | `<service>`, `<version>` | The port's name and version, a sanctioned difference |
| Program name in a usage line | `<program>` | The port's name, a sanctioned difference |
| `content-length` | `<body length>` | Follows from the body, which is compared. Only when it is right |
| Key and ticket a BYOC `init` answers, and the stored `byoc_key` | `<byoc key>`, `<byoc ticket>` | Random. Only 32 bytes in base64url or in Postgres's hex form. A `Ticket` step checks the ticket against the key |
| `execution_time` of `_sqlx_migrations` | `<nanoseconds>` | How long a migration took. Only when it is a count, not the -1 of an unfinished one |
| Order of provider calls in a segment, and of rows in a table | Sorted | Background work is concurrent, and a table has no order |
| Order of the rows of `engine.persona_genomes` by time | Nothing | Upstream seeds the files in the order the file system lists them |
| Order of the rows of `engine.llm_generations` by time | Nothing | The background work of a turn asks its models at the same time |

The fake provider answers by a hash of the conversation without the system prompt, so the clock and the dice do not change a reply.
