# Benchmark

Two implementations of one engine, measured side by side: eros-engine in Rust at the tag in [`UPSTREAM`](../../UPSTREAM), and this port of it in C++. The results are in one report for each platform:

- [linux/amd64](linux-amd64.md)
- [linux/arm64](linux-arm64.md)
- [darwin/arm64](darwin-arm64.md)

## What is run

Both executables run in the same job on the same machine, one after the other, for several rounds: Rust, C++, Rust, C++ and so on. They get the same model configuration (`tools/rig/rig.toml`, with the persona's silences off, so that every turn has a reply), the same environment and the same requests, and the background sweepers are off. Every round has a new database, which the executable under test migrates and seeds.

A turn is a text message on `POST /comp/chat/{session}/message/stream` with all that follows from it: the streamed reply, and in the background the affinity evaluation, its summary and the memories. "Work done" in each report counts the calls to the model provider and the rows written, which have to be alike for the comparison to mean anything. A report says so when they are not. Some of the work hangs on the persona's clock, such as asking to eat together at noon in Chicago, so a run that spans such an hour has unequal rounds.

On Linux both executables come out of container images, the C++ one built from `docker/Dockerfile` as a release is. Each is started as a plain process with the C library and the other libraries of its own image, so that no container is timed. On macOS upstream releases no executable, so the job builds it at the tag with the command upstream's image is built with.

## What each figure means

| Metric | How it is measured |
|---|---|
| Throughput | 64 clients, each sending the next turn as soon as the last one ended, a fixed number of turns, and a model provider that answers without a wait. The first figure ends with the last final frame, the second when the background work is done too |
| Processor time per turn | In the throughput part, background work included, all threads together. Postgres shares the machine, so this is where the servers differ by themselves |
| Latency | 32 clients in the same way, the provider streaming 40 chunks at 20 ms each. From the request to the first server-sent event, and to the final frame. On Linux a second pass has clients that acknowledge every packet at once; see below |
| Memory | Resident set size with 256 streams of 10 s open. On Linux the peak is the kernel's own, on macOS the greatest of samples 50 ms apart |
| Size | The executable stripped and as published, and the files of the container image |
| Cold start | From the start of the process to the first successful `GET /healthz`, asked again every half millisecond |

Percentiles are the nearest rank, worked out for each round. Between rounds the median is shown, with the least and the greatest.

Neither server turns Nagle's algorithm off on its connections, so the first event, which follows the head of the response, waits until the client has acknowledged the head. Linux delays that by about 40 ms, and so the first frame takes about that long there from either server. The rows "immediate acknowledgements" are without that wait.

Hosted runners share their hardware with others, and their speed varies between runs and within one. Figures of different platforms, or of different runs, are not to be compared. Where the ranges of two figures overlap, the run does not tell them apart.

Postgres runs with its default settings but for `synchronous_commit = off` on the benchmark's databases: a commit does not wait for the runner's disk.

## Running it

The `Benchmark` workflow is started by hand on a branch (`gh workflow run benchmark.yml --ref <branch>`) and leaves an artefact for each platform with the report and the raw figures as JSON. It commits nothing. To renew the reports for a release, run it on the commit to be released, then copy each `<platform>.md` here:

```
gh run download <run-id> --pattern 'benchmark-*' --dir <new-directory>
cp <new-directory>/benchmark-*/*.md docs/benchmark/
```

By hand, against a Postgres with pgvector on which the user is a superuser:

```
tools/bench/describe.py file rust <executable> <directory> --source <text> --build <text>
tools/bench/describe.py file cpp <executable> <directory> --source <text> --build <text>
DATABASE_URL=postgres://…/postgres tools/bench/measure.py <results> <directory>/{rust,cpp}.json
tools/bench/report.py <results> <platform>
```

`measure.py --rounds 1 --scale 0.05` is a quick look at whether everything works.
