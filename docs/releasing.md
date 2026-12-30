# Releasing

A release is a `v*` tag on `main`. Pushing the tag starts `.github/workflows/release.yml`, which builds everything, checks it and publishes it to GHCR. No file is edited to cut one: the version is the tag in `UPSTREAM`, and a suffix, if there is one, comes from the tag alone.

| Tag | What it is | Moves |
|---|---|---|
| `v3.0.3` | The release that follows eros-engine v3.0.3 | `latest` |
| `v3.0.3-1`, `v3.0.3-2` | A fix on the C++ side; same upstream tag | `latest` |
| `v3.0.3-dev.1` | A pre-release | `latest-dev` |

The workflow refuses any other tag, and a tag whose commit is not on `main`.

## Cutting one

1. Check that `UPSTREAM` on `main` names the tag to follow, and that CI was green on the pull request merged last. CI does not run on `main` itself.
2. Tag that commit and push the tag:

   ```sh
   git fetch origin
   git tag v3.0.3-1 origin/main
   git push origin v3.0.3-1
   ```

3. Wait for the Release run. If it fails, nothing has a tag on GHCR unless the failure is in the `publish` job. Re-run the failed jobs when the cause was outside the repository. Otherwise delete the tag, fix `main` and tag again; once the `publish` job has started, take the next number instead.

GHCR creates a package as private. After the first release, make `eros-engine-cpp` public in the package's settings, once.

A fix release for an older `UPSTREAM` moves `latest` back to that version. Point it at the newest release again as under "Rolling back".

## What is published

All in the package `ghcr.io/etherfunlab/eros-engine-cpp`; `<version>` is the tag without its `v`.

| Tag | What |
|---|---|
| `<version>`, and `latest` or `latest-dev` | The image, for linux/amd64 and linux/arm64 |
| `<version>-darwin-arm64` | An archive for Macs with Apple silicon and macOS 15 or later: the executable, licences, and the example configuration, personas and migrations |

The archive is fetched with [oras](https://oras.land):

```sh
oras pull ghcr.io/etherfunlab/eros-engine-cpp:3.0.3-darwin-arm64
```

Its example files are under `share/eros-engine-cpp/`: name them with `MODEL_CONFIG_PATH`, and as the argument of `seed-personas`.

The image runs `serve` by default and takes any other subcommand as its argument. `serve` does not migrate the database: run `migrate` with the new image first.

A failed run can leave images without a tag in the package. They can be deleted.

## Rolling back

A deployment that names a version goes back by naming the one before. To take a bad release out of `latest`, point `latest` at the version before it (`latest-dev` likewise):

```sh
docker buildx imagetools create -t ghcr.io/etherfunlab/eros-engine-cpp:latest \
  ghcr.io/etherfunlab/eros-engine-cpp:3.0.3
```

Then release the fix under the next number. Do not move or reuse a published tag.

Migrations go one way: an older image's `migrate` refuses a database that has a newer migration. Going back across a change of `UPSTREAM` that added migrations needs a backup of the database from before the upgrade.
