# Stage 2: `llm` — design

Stage 2 of [the overall design](2026-12-13-eros-engine-cpp-0-1-design.md): the `llm` component, a port of upstream's `crates/eros-engine-llm` at the tag in `UPSTREAM`. It covers model configuration, the chat and embedding providers, BYOK transport, and the reply cleaners. The overall design asks this stage's spec to fix the regular-expression subset; that is the second half of this document.

## Intent

The server (stages 4 and 5) calls models only through `llm`. Every request it sends to a provider, every byte of a streamed reply it relays, and every configuration it accepts or refuses must equal upstream's. Prompt text is checked at the provider boundary, so a difference here surfaces as a difference everywhere above it.

## Goals

- **Every public item of `eros-engine-llm`** has its counterpart in the `eros_llm` library, with upstream's names. That covers:
  - `model_config`: the TOML format, the `model_config.d` directory, every validation;
  - `openrouter`: chat, streaming, the fallback chain, custom providers;
  - `voyage` and `embedding`;
  - `byok`;
  - `failure` and `error`;
  - `provider`;
  - `stream_clean`, `stream_scrub` and `byte_bpe`.
- **Equivalence, checked against upstream's own output**, on all three platforms and under the sanitisers (see "Checking equivalence").
- **A fake provider** that answers chat completions (streamed and not) and embeddings deterministically, and records every request. It serves this stage's tests and stage 4's differential rig.

Done when:
- every carried example configuration loads;
- the golden suite passes on all three platforms;
- a streamed chat and an embedding request work end to end against the fake provider;
- the freshness job confirms the goldens match the pinned tag.

## Non-goals

- The server's use of `llm`, such as pipelines and routes. That belongs to stages 4 and 5.
- Matching the text of error messages that never reach an HTTP response or a stored row. Configuration errors stop start-up and name the problem, but their wording is free.
- Regular expressions outside the subset below.

## Anti-goals

- **Upstream code in the tree or in the link line.** The golden generator is this repository's own source. Cargo fetches the upstream crate at the pinned tag into a build directory; nothing from it is committed, and nothing from it is linked into a C++ target.
- **A pattern that runs differently.** A regular expression the C++ cannot match exactly as upstream does is refused (see "Regular expressions").

## Constraints

- Stack from the overall design:
  - Boost.Asio and Boost.Beast for HTTP, on C++20 coroutines;
  - OpenSSL for TLS;
  - nlohmann/json for JSON, using `core`'s `Json` and `Value`;
  - Catch2 for tests;
  - RE2 for matching.
- The upstream crate versions that fix behaviour, from upstream's `Cargo.lock`: `regex` 1.13.1, `regex-syntax` 0.8.11, `toml` 0.8.23, `reqwest` 0.12.28, `eventsource-stream` 0.2.3.
- The JSON text-layer differences in the overall design's "Known hazards" stay deferred to stage 4. The golden cases do not exercise them.

## Approaches to checking equivalence

The overall design decided that components other than `core` are checked against the Rust engine rather than by porting its tests. Stage 4's server-level rig is not built yet, and most of `llm` is reached by the server only indirectly.

| Considered | Trade-off |
|---|---|
| Live library comparison in CI: Rust and C++ harnesses read the same cases and a script compares outputs | No stored expectations; but every CI run builds the Rust side, and only one Linux job compares |
| **Chosen: golden files from the Rust side, with a freshness job** | Every platform and the sanitiser build check against upstream's answers; the stored outputs are readable in review; they must be regenerated when `UPSTREAM` moves |
| Comparison through the fake provider only | No new tooling, but it cannot reach configuration validation, regex analysis or stream cleaning on their own |

## Checking equivalence

### Cases and goldens

- **Cases.** `llm/tests/cases/<area>.jsonl`, one case per line: `{"id": …, "op": …, "input": …}`. The `op` names an upstream public function or a short sequence of calls. Examples: `model_config.load` over a directory of TOML files, `stream_scrub.feed` over a list of deltas, `classify` over a pattern, `byte_bpe.repair` over a string.
- **Generator.** `tools/llm-golden/` is a Rust crate written for this repository, under MIT. Its `Cargo.toml` depends on `eros-engine-llm` by git at the pinned tag, and a CI check holds that tag equal to `UPSTREAM`. It reads every case file and writes `llm/tests/golden/<area>.jsonl`: one line per case, `{"id", "ok": <value>}` with the upstream result serialised as JSON, or `{"id", "error": {"kind", "text"?, "text_prefix"?}}` with the error's variant and as much of its text as "Error text" below compares; a network case adds the requests the fake provider recorded, and a structure case is `{"id", "outcomes", "draws"}` (see "Randomness"). `tools/llm-golden/src/case.rs` defines the format.
- **C++ runner.** A Catch2 suite reads the same cases, runs the C++ library, and compares its result with the golden line, byte for byte after the JSON is sorted. It runs in every build-test and sanitiser job.
- **Freshness job.** One Linux CI job:
  - builds the generator;
  - regenerates every golden;
  - fails on `git diff --exit-code`.

  Changing a case, or moving `UPSTREAM`, means regenerating the goldens in the same commit.
- **Network cases.** A case that needs a provider starts the fake provider with a scripted reply. The case's result is:
  - what the client returned;
  - the requests the fake provider recorded: method, path, the headers upstream sets, and the body.

  The Rust side and the C++ side each run against their own fake-provider instance with the same script.
- **Randomness.** Three things upstream draws at random are checked by structure, not by value, as the overall design's "Equivalence" says. Structure means the drawn value lies in the allowed set, and the weights hold over many draws. The three are:
  - the weighted `ModelSpec::select`;
  - `DisplayOverride::Random`;
  - the BYOK generation id.
- **Coverage bar.** The case corpus must reach all of these:
  - every public function and method of the crate has at least one case;
  - every error branch of every `validate_*`/`resolve_*` method has a case that reaches it;
  - every carried example configuration is a case;
  - every input that an upstream test passes to a public item becomes a case. The tests themselves are not ported; their inputs are mined for coverage.
  - every public constant, every default prompt text included, is dumped by one case, so drift in carried text fails the suite.
- **Refused by design.** A case may carry `"cpp": "refused"`. This is for a pattern outside the regular-expression subset that upstream accepts. The generator still records upstream's answer; the C++ runner asserts the refusal instead.
- **Private upstream items** are checked through the public items that use them. Upstream's `head_decision_bound`, for example, is checked through `StreamScrubber` outputs over deltas split at every position. The generator never reimplements upstream logic.
- **Error text.** Errors are compared in two parts:
  - **Kind and wording.** The kind (variant) always matches. Text that upstream writes from its own format strings matches byte for byte. Text that reqwest writes at its top level also matches byte for byte. That is a fixed set of templates: `error sending request for url (…)`, `error decoding response body`, `error reading a body from connection`, `request or response body error`.
  - **Detail.** Below that, detail text from serde_json's decode messages and eventsource-stream's transport wrapper is compared after normalisation: only its first clause, up to ` at line`, has to match. That text reaches the `gateway_errors` rows, so a residual difference in it is recorded under the overall design's "Known hazards".

### C++ unit tests

Unit tests in C++ cover what goldens cannot express. Examples:
- coroutine cancellation and timeouts. The timeout durations are upstream's constants, and only tests may override them with shorter ones, so no test waits 45 seconds;
- the BYOK address guard against a resolver that answers with private addresses;
- connection reuse.

## The fake provider

- **Language.** Python 3 with the standard library only, at `tools/fake-provider/`. Stage 4's rig reuses it.
- **Endpoints.**
  - `POST /api/v1/chat/completions` and `POST /v1/chat/completions`, both streamed (SSE) and not;
  - `POST /v1/embeddings`, in both the Voyage shape and the OpenAI-compatible shape used by `EmbedHttpClient` and custom providers' `embeddings` URLs;
  - an OpenRouter-shaped error body.
- **Scripts.** A JSON script is a list of rules. Each rule matches a request by path, `model` and an optional substring of the body, and is used a given number of times. A rule names the status, the headers, the body or the SSE chunks, and per-chunk delays. It can also break the stream deliberately with a malformed frame, a stall, or a dropped connection. Matching by content rather than by order keeps concurrent requests deterministic.
- **Defaults.** A request no rule matches gets a deterministic answer:
  - **chat:** a fixed reply built from the request's last message;
  - **embeddings:** for each input, a vector of the requested dimension (512 when none is given). It is built from SHA-256 of the input text, expanded by counter and normalised to unit length.
- **Recording.** Every request received is appended to a JSONL log.
- **Start-up.** It binds a port given on the command line, or port 0 with the chosen port printed on its first line, so tests can start it as a fixture.

## Regular expressions

Upstream compiles `output_regex` patterns from operator configuration (`model_config`) and from BYOK requests (`byok::compile_pattern`, size-limited to 1 MiB). It reads each pattern's syntax tree in three places:
- `stream_scrub::classify`, which chooses the streaming strategy: head-anchored, bracket span, or opaque;
- `head_decision_bound`;
- `byok::replacement_is_non_growing`, which computes the shortest match.

### The subset

A pattern is in the subset when it parses under this grammar. The grammar is `regex-syntax` 0.8 syntax with only these forms.

- **Literal.**
  - Any Unicode scalar other than a metacharacter.
  - An escaped metacharacter: `\\ \. \+ \* \? \( \) \| \[ \] \{ \} \^ \$ \# \& \- \~`.
  - `\n`, `\r`, `\t`.
- **Any character.** `.`: every scalar except `\n`, or every scalar under the `s` flag.
- **Perl classes.** `\d \D \s \S \w \W`, with Unicode meaning, as `regex-syntax` gives them by default.
- **Unicode classes.** `\p{…}` and `\P{…}` for:
  - the general categories `L Lu Ll Lt Lm Lo M N Nd P S Z` and their long names;
  - the scripts `Han Hiragana Katakana Hangul Latin Cyrillic Greek`.
- **Bracket class.**
  - `[...]` or `[^...]`, holding literals, escaped literals, ranges `a-z`, Perl classes and Unicode classes.
  - A leading `]` or a leading or trailing `-` is literal.
  - Nested classes and the set operations `&&`, `--` and `~~` are outside the subset.
- **Anchors.** `^` and `$` (start and end of the text; of a line under the `m` flag), `\A`, `\z`.
- **Repetition.** `*`, `+`, `?`, `{n}`, `{n,}` and `{n,m}`, each with an optional lazy `?`. `n` and `m` are at most 1000.
  - That cap is RE2's, not upstream's: `regex-syntax` accepts larger counts. A count above 1000 is therefore outside the subset and refused, as is any pattern RE2 itself fails to compile, such as nested repetitions whose product is too large.
  - Such patterns get `"cpp": "refused"` cases.
- **Groups.**
  - `( … )`;
  - `(?: … )`;
  - `(?P<name> … )` and `(?<name> … )`, where a name is `[_A-Za-z][_A-Za-z0-9]*`;
  - alternation `|`.
- **Flags.** Only `s` and `m`, both as `(?sm)` and as `(?s: … )`, and their negations.

Outside the subset:
- `\b`, `\B` and the other word-boundary forms. RE2's are ASCII-only, while upstream's are Unicode.
- The `i`, `x`, `u`, `U` and `R` flags.
- Octal escapes, `\x`/`\u` hex escapes, and `\pN` without braces.
- Any other `\p{…}` name.

Coverage check: every pattern in upstream's documentation and example configuration at the pinned tag is in the subset (they are all of the form `\s*\[…[：:][^\]]*\]\s*$`). So is every pattern used in upstream's `stream_scrub` and `byok` tests except the deliberately exotic ones (`\b`, `(?i)`).

### Analysis

A parser written for this repository turns a subset pattern into a syntax tree, and computes from it what upstream reads from `regex-syntax`'s HIR:
- `minimum_len` and `maximum_len`, in UTF-8 bytes;
- the look set and the prefix look set;
- the classification of `stream_scrub::classify`;
- `head_decision_bound`.

Each is defined by `regex-syntax` 0.8.11's behaviour, and the goldens hold its answers for every pattern case.

### Matching

- **Translation to RE2.** Every class is written as an explicit list of code-point ranges: Perl classes, Unicode classes, `.`, and bracket classes with their negation already applied. The ranges come from a table generated from `regex-syntax` 0.8.11's Unicode data and committed with its generator, so RE2's own Unicode tables never decide a match. Anchors, repetition, groups and alternation translate directly. Both engines match leftmost-first.
- **Iteration and replacement are implemented here, not by RE2's rewriter.**
  - The next-match position after an empty match follows the `regex` crate's `find_iter`.
  - The replacement string follows `regex`'s expansion rules: `$1`, `${1}`, `$name`, `${name}`, and `$$`; an unknown group expands to nothing; the longest name wins in `$name`.
- **Size limit.** The port counts, from the syntax tree, the memory `regex-automata` 0.4.18's Thompson compiler would account for the pattern (forward and reverse NFA, with its UTF-8 class caches). A pattern whose count comes within 4 KiB of the limit is refused, as is any pattern RE2 cannot compile. So the port never accepts a pattern upstream rejects as too big; it refuses a few that upstream accepts just under the limit, and nested counts whose product RE2 cannot compile.

### Refusal

A pattern outside the subset is refused, never run differently:
- in operator configuration, start-up fails and names the rule and the pattern;
- in a BYOK request, the request gets the 400 that upstream gives an invalid pattern.

## Calls made in this design

These were the builder's to make; each can be revisited:
- **TOML parsing:** a port of `toml_edit` 0.22.27's parser and table rules (the parser behind `toml` 0.8.23), not a C++ TOML library. The available libraries follow TOML 1.1, which accepts documents `toml` 0.8.23 refuses. Acceptance, rejection and values are checked against `toml` 0.8.23 through the goldens.
- **Fake provider:** Python with the standard library only, so the rig in stage 4 can use it without a build.
- **Unicode class data:** generated from `regex-syntax` (MIT/Apache-2.0), not taken from RE2.
- **Library layout:** an `llm/` directory beside `core/` and `server/`. The library target is `eros_llm`. The test runner is a separate executable, `eros_llm_tests`.

## Transport

- **HTTP version.** HTTP/1.1 over TLS. Upstream's reqwest may negotiate HTTP/2 with a provider. Which version carries a request is not observable to a client of the server, nor in what the provider receives.
- **Trust anchors.** OpenSSL's default verify paths: the system store on Linux, and `/etc/ssl/cert.pem` on macOS. The container image installs the distribution's CA certificates.
- **Proxies.** The non-BYOK client honours `HTTPS_PROXY`, `HTTP_PROXY`, `ALL_PROXY` and `NO_PROXY` as reqwest does by default, using CONNECT for HTTPS. The BYOK client ignores proxies, as upstream's does.
- **Recorded headers.** The comparison covers the headers upstream sets explicitly and the body. Examples of explicit headers: `authorization`, `content-type`, `accept` on streaming calls, the OpenRouter attribution headers, and custom providers' configured headers. Headers the HTTP library adds by itself (`host`, `content-length`, reqwest's `accept: */*`) are excluded.

## What the server must do with this library

The library reproduces upstream's crate, which leaves these duties to upstream's server. The server port takes them on.

- **BYOK URLs.** `byok::build_http(false)` connects to an IP-literal URL directly, as hyper-util does: the guarded resolver sees only host names. Before any request is made, upstream's server URL check refuses an IP-literal host that `byok::address_allowed` refuses, unless private networks are allowed. The server port carries that check; without it, a BYOK request can reach a private address.
- **BYOK headers.** `http::HeaderMap` does not refuse CR or LF in a value, and `http::Client::send` throws on a header value of 64 KiB or more. The server validates BYOK keys and headers with upstream's limits before it builds a map.
- **BYOK rules.** The library applies whatever `output_regex` rules it is given, in sequence, so a replacement longer than its match compounds from rule to rule. Upstream's server refuses a BYOK rule set past its count and length limits, and any rule that `byok::replacement_is_non_growing` refuses. The server port carries those checks.
- **BYOK requests stream.** Only `execute_stream_as` drops the URL from error text and redacts BYOK secrets, as upstream does. The error text of `execute` and `execute_vision` keeps the URL, query included. BYOK requests take the streamed path, as upstream's server sends them.
- **Exceptions stay with their request.** `DeltaStream::next()` throws `std::logic_error` where upstream's code panics: for example, on a stream body that starts with a byte-order mark, which a BYOK endpoint controls. Every coroutine the server spawns catches it and turns it into that request's error. An exception escaping a detached coroutine ends the process; upstream's panic ends only its own task.
- **Lifetimes.** An `io_context` outlives every `http::Client`, `Response` and `DeltaStream` made on it.
- **Cancellation.** When an outer deadline cancels `send` during the connect step, the error reads as a connect timeout to the provider. The server decides its own deadlines by its own timer, not by that error. It runs any call it bounds with `cancel_after` on a strand, since Asio's timed cancellation can lose its completion when two threads finish at once.
- **JSON features.** Upstream's server enables serde_json's `raw_value` feature, which changes how an object key `$serde_json::private::RawValue` parses. The library's reader follows the crate's feature set. The server's reader follows the server's.
- **Threads.** The server runs the client on a multi-threaded executor, and its tests do too, including under sanitisers.

## Left to the builder

- Internal layout of `llm/`, and the error-handling convention (`std::expected` or exceptions) inside it.
- The JSON shape of each case and golden line, provided it is stable and sorted.
- How the C++ runner starts and stops the fake provider.
- The HTTP connection pool's structure, provided it keeps upstream's connect timeout (5 s), idle timeout (300 s) and streaming idle timeout (45 s).
