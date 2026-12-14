// SPDX-License-Identifier: MIT
//! One fake provider (`tools/fake-provider/fake_provider.py`) started for one case.

use std::fs;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdout, Command, Stdio};

use serde_json::Value;

pub struct Fake {
    child: Child,
    // Held so the pipe stays open for as long as the provider runs.
    _stdout: BufReader<ChildStdout>,
    port: u16,
    log: PathBuf,
}

impl Fake {
    /// Starts the provider on a port the kernel picks, with `script` as its rules; its script
    /// and log files go in `work`, an existing directory.
    pub fn start(repo: &Path, work: &Path, script: &Value) -> Result<Fake, String> {
        let script_path = work.join("script.json");
        let log = work.join("log.jsonl");
        fs::write(&script_path, script.to_string())
            .map_err(|e| format!("cannot write {}: {e}", script_path.display()))?;
        let program = repo.join("tools/fake-provider/fake_provider.py");
        let mut child = Command::new("python3")
            .arg(&program)
            .args(["--port", "0", "--script"])
            .arg(&script_path)
            .arg("--log")
            .arg(&log)
            .stdout(Stdio::piped())
            .spawn()
            .map_err(|e| format!("cannot start python3 {}: {e}", program.display()))?;
        let mut stdout = BufReader::new(child.stdout.take().ok_or("no stdout pipe")?);
        let mut first = String::new();
        let read = stdout.read_line(&mut first);
        let port = read
            .map_err(|e| e.to_string())
            .and_then(|_| first.trim().parse::<u16>().map_err(|e| e.to_string()));
        match port {
            Ok(port) => Ok(Fake {
                child,
                _stdout: stdout,
                port,
                log,
            }),
            Err(why) => {
                let _ = child.kill();
                let _ = child.wait();
                Err(format!(
                    "the fake provider printed {first:?} instead of its port ({why})"
                ))
            }
        }
    }

    pub fn port(&self) -> u16 {
        self.port
    }

    /// The requests the provider has received, oldest first, each as `{method, path, headers,
    /// body}`: the provider's log line without its `conn` field. Which headers a request shows
    /// is the provider's own rule, so a header an HTTP library adds by itself (`host`,
    /// `content-length`, `accept: */*`) is not there and one the caller set is.
    pub fn requests(&self) -> Result<Vec<Value>, String> {
        let text = fs::read_to_string(&self.log)
            .map_err(|e| format!("cannot read {}: {e}", self.log.display()))?;
        text.lines()
            .map(|line| {
                let mut entry: Value = serde_json::from_str(line)
                    .map_err(|e| format!("bad line in the fake provider's log: {e}"))?;
                if let Some(map) = entry.as_object_mut() {
                    map.remove("conn");
                }
                Ok(entry)
            })
            .collect()
    }
}

impl Drop for Fake {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}
