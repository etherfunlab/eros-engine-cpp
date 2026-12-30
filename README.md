# eros-engine-cpp

A C++ implementation of [eros-engine](https://github.com/etherfunlab/eros-engine), under the MIT licence.

It follows the eros-engine release named in [`UPSTREAM`](UPSTREAM) and behaves the same, apart from the differences listed in [the design](docs/superpowers/specs/2026-12-13-eros-engine-cpp-0-1-design.md#sanctioned-differences). For what the engine does, how to configure it and its API, read the [eros-engine documentation](https://github.com/etherfunlab/eros-engine#readme).

The repository is also an example of [etherfunlab/workflow](https://github.com/etherfunlab/workflow) in use, and holds a [benchmark comparing the two implementations](docs/benchmark/README.md).

## State of the port

There is no release yet. `main` serves the streamed text turn with what follows it, queued turns, voice turns, sessions, personas, relationships, memories, the town, group management and the service routes, and runs the background sweepers. A turn does not yet send pictures or open dates, and proactive messages, group turns and `/docs` are missing. The [stage 5 design](docs/superpowers/specs/2026-12-25-stage-5-server-design.md) lists what is still to come.

## Licence

MIT, see [LICENSE](LICENSE). Files under `carried/` are covered by [NOTICE](NOTICE).
