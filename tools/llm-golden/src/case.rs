// SPDX-License-Identifier: MIT
//! Cases: reading a case file, the placeholders, running one case against its op, and the golden
//! line it produces.
//!
//! A case file is JSONL, one object per line: `id`, `op`, `input`, and the optional `covers`,
//! `from_test`, `script`, `script2`, `env`, `files`, `cwd`, `cpp`, `check` and `draws`. A golden
//! line is `{"id", "ok": <value>}` or `{"id", "error": {"kind", "text"?, "text_prefix"?}}`, plus
//! `"requests"` (and `"requests2"`) when the case has a `script` (and `script2`), or
//! `{"id", "outcomes", "draws"}` for a `check: "structure"` case.
//!
//! Placeholders: `{{base}}` and `{{base2}}` are `http://127.0.0.1:<port>` of the fake provider
//! started from `script` and `script2`, `{{dead}}` a port that was bound and closed, `{{dir}}` the
//! scratch directory that holds `files`. They are substituted into every string of the case's
//! `input`, the values of `env` and the text of `files`; in a result, every string and object key
//! has them put back.
//!
//! `env` sets the variables it names for the case, and a `null` value unsets one (the machine's
//! value comes back afterwards, as every other); the proxy variables are cleared whatever it says.

use std::collections::BTreeMap;
use std::env;
use std::ffi::OsString;
use std::fs;
use std::future::Future;
use std::net::TcpListener;
use std::path::{Path, PathBuf};
use std::process;
use std::sync::atomic::{AtomicUsize, Ordering};

use base64::Engine as _;
use base64::engine::general_purpose::STANDARD;
use serde::Deserialize;
use serde_json::{Map, Value, json};
use tokio::runtime::{Handle, Runtime};

use crate::fake::Fake;
use crate::ops;

/// What an op needs from the run it is part of.
pub struct Ctx {
    handle: Handle,
}

impl Ctx {
    /// Runs an upstream async fn to completion.
    pub fn block_on<F: Future>(&self, future: F) -> F::Output {
        self.handle.block_on(future)
    }
}

/// What an op returns: a value, or an error as its variant name and the text the golden holds.
pub enum Outcome {
    Ok(Value),
    Err {
        kind: String,
        text: Option<String>,
        text_prefix: Option<String>,
    },
}

impl Outcome {
    pub fn ok(value: Value) -> Outcome {
        Outcome::Ok(value)
    }

    pub fn err(kind: &str, text: Option<&str>, text_prefix: Option<&str>) -> Outcome {
        Outcome::Err {
            kind: kind.to_owned(),
            text: text.map(str::to_owned),
            text_prefix: text_prefix.map(str::to_owned),
        }
    }
}

/// The content of one file of a case's `files`: text, or `{"b64": …}` for bytes.
#[derive(Clone, Debug, Deserialize)]
#[serde(untagged)]
pub enum FileBody {
    Text(String),
    Bytes { b64: String },
}

#[derive(Clone, Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Case {
    pub id: String,
    pub op: String,
    pub input: Value,
    #[allow(
        dead_code,
        reason = "read by the coverage script, not by the generator"
    )]
    pub covers: Option<Vec<String>>,
    #[allow(
        dead_code,
        reason = "read by the coverage script, not by the generator"
    )]
    pub from_test: Option<Value>,
    pub script: Option<Value>,
    pub script2: Option<Value>,
    pub env: Option<BTreeMap<String, Option<String>>>,
    pub files: Option<BTreeMap<String, FileBody>>,
    pub cwd: Option<String>,
    #[allow(dead_code, reason = "read by the C++ runner, not by the generator")]
    pub cpp: Option<String>,
    pub check: Option<String>,
    pub draws: Option<u32>,
}

fn validate(case: &Case) -> Result<(), String> {
    if let Some(cpp) = &case.cpp
        && cpp != "refused"
    {
        return Err(format!("`cpp` is {cpp:?}, the only value is \"refused\""));
    }
    if let Some(from_test) = &case.from_test {
        let is_name = |v: &Value| v.is_string();
        let ok = is_name(from_test) || from_test.as_array().is_some_and(|a| a.iter().all(is_name));
        if !ok {
            return Err("`from_test` is a test name or a list of them".to_owned());
        }
    }
    match (case.check.as_deref(), case.draws) {
        (None, None) => Ok(()),
        (Some("structure"), Some(draws)) if draws > 0 => Ok(()),
        (Some("structure"), _) => Err("a structure case needs `draws` of at least 1".to_owned()),
        (Some(other), _) => Err(format!(
            "`check` is {other:?}, the only value is \"structure\""
        )),
        (None, Some(_)) => Err("`draws` goes with `check: \"structure\"`".to_owned()),
    }
}

/// The cases of one case file, in file order. Blank lines are skipped.
pub fn read_cases(path: &Path) -> Result<Vec<Case>, String> {
    let text =
        fs::read_to_string(path).map_err(|e| format!("cannot read {}: {e}", path.display()))?;
    let mut cases: Vec<Case> = Vec::new();
    for (index, line) in text.lines().enumerate() {
        if line.trim().is_empty() {
            continue;
        }
        let at = format!("{}:{}", path.display(), index + 1);
        let case: Case = serde_json::from_str(line).map_err(|e| format!("{at}: {e}"))?;
        validate(&case).map_err(|e| format!("{at}: case {}: {e}", case.id))?;
        if cases.iter().any(|c| c.id == case.id) {
            return Err(format!("{at}: the id {} is used twice", case.id));
        }
        cases.push(case);
    }
    Ok(cases)
}

const LOOPBACK: &str = "http://127.0.0.1:";

/// The values behind the placeholders of one case.
struct Placeholders {
    base: Option<u16>,
    base2: Option<u16>,
    dead: u16,
    dir: String,
}

fn origin(port: u16) -> String {
    format!("{LOOPBACK}{port}")
}

impl Placeholders {
    fn forward(&self, text: &str) -> String {
        let mut out = text
            .replace("{{dir}}", &self.dir)
            .replace("{{dead}}", &origin(self.dead));
        if let Some(port) = self.base {
            out = out.replace("{{base}}", &origin(port));
        }
        if let Some(port) = self.base2 {
            out = out.replace("{{base2}}", &origin(port));
        }
        out
    }

    /// `text` with every origin of a known port, and the scratch directory, put back as their
    /// placeholders. An origin is read to the end of its digits, so port 1234 never eats the
    /// front of port 12345.
    fn restore(&self, text: &str) -> String {
        let named = [
            (self.base, "{{base}}"),
            (self.base2, "{{base2}}"),
            (Some(self.dead), "{{dead}}"),
        ];
        let mut out = String::with_capacity(text.len());
        let mut rest = text;
        while let Some(at) = rest.find(LOOPBACK) {
            out.push_str(&rest[..at]);
            let digits_from = at + LOOPBACK.len();
            let digits = rest[digits_from..]
                .bytes()
                .take_while(u8::is_ascii_digit)
                .count();
            let end = digits_from + digits;
            let port = rest[digits_from..end].parse::<u16>().ok();
            match named
                .iter()
                .find(|(known, _)| known.is_some() && *known == port)
            {
                Some((_, placeholder)) => out.push_str(placeholder),
                None => out.push_str(&rest[at..end]),
            }
            rest = &rest[end..];
        }
        out.push_str(rest);
        out.replace(&self.dir, "{{dir}}")
    }

    fn restore_value(&self, value: Value) -> Value {
        map_strings(value, &mut |text| self.restore(text))
    }
}

/// `value` with `f` applied to every string and every object key.
fn map_strings(value: Value, f: &mut dyn FnMut(&str) -> String) -> Value {
    match value {
        Value::String(text) => Value::String(f(&text)),
        Value::Array(items) => {
            Value::Array(items.into_iter().map(|item| map_strings(item, f)).collect())
        }
        Value::Object(map) => {
            let mut out = Map::new();
            for (key, item) in map {
                out.insert(f(&key), map_strings(item, f));
            }
            Value::Object(out)
        }
        other => other,
    }
}

/// A scratch directory tree, removed when dropped.
struct Scratch {
    root: PathBuf,
}

impl Scratch {
    fn new() -> Result<Scratch, String> {
        static COUNTER: AtomicUsize = AtomicUsize::new(0);
        let name = format!(
            "llm-golden-{}-{}",
            process::id(),
            COUNTER.fetch_add(1, Ordering::Relaxed)
        );
        let root = env::temp_dir().join(name);
        fs::create_dir_all(&root).map_err(|e| format!("cannot create {}: {e}", root.display()))?;
        // The canonical path, so a result that holds a resolved path still reads `{{dir}}`.
        let root = root.canonicalize().map_err(|e| e.to_string())?;
        Ok(Scratch { root })
    }

    fn subdir(&self, name: &str) -> Result<PathBuf, String> {
        let path = self.root.join(name);
        fs::create_dir(&path).map_err(|e| format!("cannot create {}: {e}", path.display()))?;
        Ok(path)
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.root);
    }
}

fn write_files(
    dir: &Path,
    files: &BTreeMap<String, FileBody>,
    sub: &mut dyn FnMut(&str) -> String,
) -> Result<(), String> {
    for (name, body) in files {
        let target = dir.join(name);
        if let Some(parent) = target.parent() {
            fs::create_dir_all(parent)
                .map_err(|e| format!("cannot create {}: {e}", parent.display()))?;
        }
        let bytes = match body {
            FileBody::Text(text) => sub(text).into_bytes(),
            FileBody::Bytes { b64 } => STANDARD
                .decode(b64)
                .map_err(|e| format!("file {name}: bad base64: {e}"))?,
        };
        fs::write(&target, bytes).map_err(|e| format!("cannot write {}: {e}", target.display()))?;
    }
    Ok(())
}

/// The variables reqwest reads to find a proxy.
const PROXY_VARS: [&str; 9] = [
    "HTTP_PROXY",
    "http_proxy",
    "HTTPS_PROXY",
    "https_proxy",
    "ALL_PROXY",
    "all_proxy",
    "NO_PROXY",
    "no_proxy",
    "REQUEST_METHOD",
];

/// Clears every proxy variable, then sets the case's own variables and unsets the ones it gives no
/// value (`null`); puts the environment back when dropped.
struct EnvGuard {
    saved: Vec<(String, Option<OsString>)>,
}

impl EnvGuard {
    fn apply(set: &BTreeMap<String, Option<String>>) -> EnvGuard {
        let names = PROXY_VARS
            .iter()
            .copied()
            .chain(set.keys().map(String::as_str));
        let saved = names
            .map(|name| (name.to_owned(), env::var_os(name)))
            .collect();
        // SAFETY: cases run one at a time and the environment is only changed here, while no op
        // is running; the runtime's worker threads are idle and never read it.
        unsafe {
            for name in PROXY_VARS {
                env::remove_var(name);
            }
            for (name, value) in set {
                match value {
                    Some(value) => env::set_var(name, value),
                    None => env::remove_var(name),
                }
            }
        }
        EnvGuard { saved }
    }
}

impl Drop for EnvGuard {
    fn drop(&mut self) {
        // SAFETY: as in `apply`.
        unsafe {
            for (name, old) in self.saved.iter().rev() {
                match old {
                    Some(value) => env::set_var(name, value),
                    None => env::remove_var(name),
                }
            }
        }
    }
}

/// Changes the working directory; puts it back when dropped.
struct CwdGuard {
    old: Option<PathBuf>,
}

impl CwdGuard {
    fn apply(to: Option<&Path>) -> Result<CwdGuard, String> {
        let Some(to) = to else {
            return Ok(CwdGuard { old: None });
        };
        let old = env::current_dir().map_err(|e| e.to_string())?;
        env::set_current_dir(to).map_err(|e| format!("cannot enter {}: {e}", to.display()))?;
        Ok(CwdGuard { old: Some(old) })
    }
}

impl Drop for CwdGuard {
    fn drop(&mut self) {
        if let Some(old) = &self.old {
            let _ = env::set_current_dir(old);
        }
    }
}

/// The distinct values of `draws` draws, as a list sorted by the values' compact JSON text.
fn distinct_sorted(
    draws: u32,
    mut draw: impl FnMut() -> Result<Value, String>,
) -> Result<Vec<Value>, String> {
    let mut distinct = BTreeMap::new();
    for _ in 0..draws {
        let value = draw()?;
        distinct.insert(value.to_string(), value);
    }
    Ok(distinct.into_values().collect())
}

pub struct Runner {
    runtime: Runtime,
    repo: PathBuf,
}

impl Runner {
    pub fn new(repo: PathBuf) -> Result<Runner, String> {
        let runtime = tokio::runtime::Builder::new_multi_thread()
            .enable_all()
            .build()
            .map_err(|e| format!("cannot start the async runtime: {e}"))?;
        Ok(Runner { runtime, repo })
    }

    /// Runs one case and returns its golden line.
    pub fn run(&self, case: &Case) -> Result<Value, String> {
        let fail = |why: String| format!("case {}: {why}", case.id);
        // Declared first so it is dropped last: the guards and the providers go before it.
        let scratch = Scratch::new().map_err(&fail)?;
        let dir = scratch.subdir("dir").map_err(&fail)?;
        let start = |script: &Option<Value>, name: &str| -> Result<Option<Fake>, String> {
            match script {
                Some(script) => Ok(Some(Fake::start(
                    &self.repo,
                    &scratch.subdir(name)?,
                    script,
                )?)),
                None => Ok(None),
            }
        };
        let fake = start(&case.script, "fake").map_err(&fail)?;
        let fake2 = start(&case.script2, "fake2").map_err(&fail)?;
        // Bound after the providers, so it cannot be one of their ports.
        let dead = TcpListener::bind("127.0.0.1:0")
            .and_then(|listener| listener.local_addr())
            .map_err(|e| fail(e.to_string()))?
            .port();
        let ph = Placeholders {
            base: fake.as_ref().map(Fake::port),
            base2: fake2.as_ref().map(Fake::port),
            dead,
            dir: dir.to_string_lossy().into_owned(),
        };

        let mut unresolved = false;
        let mut sub = |text: &str| {
            let out = ph.forward(text);
            unresolved |= out.contains("{{base");
            out
        };
        let input = map_strings(case.input.clone(), &mut sub);
        let env: BTreeMap<String, Option<String>> = case
            .env
            .iter()
            .flatten()
            .map(|(name, value)| (name.clone(), value.as_deref().map(&mut sub)))
            .collect();
        write_files(
            &dir,
            case.files.as_ref().unwrap_or(&BTreeMap::new()),
            &mut sub,
        )
        .map_err(&fail)?;
        if unresolved {
            return Err(fail(
                "uses {{base}} or {{base2}} without the script that starts it".to_owned(),
            ));
        }

        let _env = EnvGuard::apply(&env);
        let _cwd = CwdGuard::apply(case.cwd.as_ref().map(|c| self.repo.join(c)).as_deref())
            .map_err(&fail)?;
        let prepared = Case {
            input,
            ..case.clone()
        };
        let mut ctx = Ctx {
            handle: self.runtime.handle().clone(),
        };
        let mut run_op = || {
            ops::dispatch(&case.op, &prepared, &mut ctx)
                .ok_or_else(|| fail(format!("unknown op {:?}", case.op)))
        };

        let mut line = Map::new();
        line.insert("id".to_owned(), json!(case.id));
        if let (Some("structure"), Some(draws)) = (case.check.as_deref(), case.draws) {
            let outcomes = distinct_sorted(draws, || match run_op()? {
                Outcome::Ok(value) => Ok(ph.restore_value(value)),
                Outcome::Err { kind, .. } => Err(fail(format!("a draw ended in error {kind}"))),
            })?;
            line.insert("outcomes".to_owned(), Value::Array(outcomes));
            line.insert("draws".to_owned(), json!(draws));
        } else {
            match run_op()? {
                Outcome::Ok(value) => {
                    line.insert("ok".to_owned(), ph.restore_value(value));
                }
                Outcome::Err {
                    kind,
                    text,
                    text_prefix,
                } => {
                    let mut error = Map::new();
                    error.insert("kind".to_owned(), json!(kind));
                    if let Some(text) = text {
                        error.insert("text".to_owned(), json!(ph.restore(&text)));
                    }
                    if let Some(prefix) = text_prefix {
                        error.insert("text_prefix".to_owned(), json!(ph.restore(&prefix)));
                    }
                    line.insert("error".to_owned(), Value::Object(error));
                }
            }
        }
        for (key, provider) in [("requests", &fake), ("requests2", &fake2)] {
            if let Some(provider) = provider {
                let requests = provider.requests().map_err(&fail)?;
                line.insert(key.to_owned(), ph.restore_value(Value::Array(requests)));
            }
        }
        Ok(Value::Object(line))
    }
}

/// Cases change the process's environment and working directory, so the tests that run one hold
/// this while they do.
#[cfg(test)]
pub fn serial() -> std::sync::MutexGuard<'static, ()> {
    static LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    LOCK.lock().unwrap_or_else(|e| e.into_inner())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn placeholders() -> Placeholders {
        Placeholders {
            base: Some(1234),
            base2: Some(12345),
            dead: 40000,
            dir: "/tmp/scratch".to_owned(),
        }
    }

    #[test]
    fn forward_fills_every_placeholder() {
        let text = "{{base}}/a {{base2}}/b {{dead}}/c {{dir}}/d";
        assert_eq!(
            placeholders().forward(text),
            "http://127.0.0.1:1234/a http://127.0.0.1:12345/b http://127.0.0.1:40000/c /tmp/scratch/d"
        );
    }

    #[test]
    fn restore_reads_an_origin_to_the_end_of_its_digits() {
        let text = "http://127.0.0.1:12345/x and http://127.0.0.1:1234/y";
        assert_eq!(placeholders().restore(text), "{{base2}}/x and {{base}}/y");
    }

    #[test]
    fn restore_leaves_other_origins_and_puts_the_directory_back() {
        let text =
            "http://127.0.0.1:9/z http://example.com:1234 /tmp/scratch/a.toml 127.0.0.1:1234";
        assert_eq!(
            placeholders().restore(text),
            "http://127.0.0.1:9/z http://example.com:1234 {{dir}}/a.toml 127.0.0.1:1234"
        );
    }

    #[test]
    fn restore_value_reaches_keys_and_nested_strings() {
        let value = json!({"http://127.0.0.1:1234": ["http://127.0.0.1:40000", 3, null]});
        assert_eq!(
            placeholders().restore_value(value),
            json!({"{{base}}": ["{{dead}}", 3, null]})
        );
    }

    #[test]
    fn distinct_values_are_sorted_by_their_text() {
        // Compact texts in byte order: `"a"` and `"b"` (0x22 first), then `10`, then `9`.
        let mut draws = vec![json!("b"), json!("a"), json!("b"), json!(10), json!(9)].into_iter();
        let outcomes = distinct_sorted(5, || Ok(draws.next().unwrap())).unwrap();
        assert_eq!(outcomes, vec![json!("a"), json!("b"), json!(10), json!(9)]);
    }

    fn parse(line: &str) -> Result<Case, String> {
        let case: Case = serde_json::from_str(line).map_err(|e| e.to_string())?;
        validate(&case).map(|()| case)
    }

    #[test]
    fn a_minimal_case_reads() {
        let case = parse(r#"{"id":"a.b","op":"harness.echo","input":[1]}"#).unwrap();
        assert_eq!(case.id, "a.b");
        assert_eq!(case.input, json!([1]));
    }

    #[test]
    fn a_misspelt_field_is_refused() {
        let err = parse(r#"{"id":"a","op":"o","input":1,"from_tests":"x"}"#).unwrap_err();
        assert!(err.contains("from_tests"), "{err}");
    }

    #[test]
    fn input_is_required() {
        assert!(parse(r#"{"id":"a","op":"o"}"#).is_err());
    }

    #[test]
    fn check_cpp_and_draws_are_validated() {
        let base = r#""id":"a","op":"o","input":1"#;
        assert!(parse(&format!("{{{base},\"cpp\":\"refused\"}}")).is_ok());
        assert!(parse(&format!("{{{base},\"cpp\":\"skipped\"}}")).is_err());
        assert!(parse(&format!("{{{base},\"check\":\"structure\",\"draws\":50}}")).is_ok());
        assert!(parse(&format!("{{{base},\"check\":\"structure\"}}")).is_err());
        assert!(parse(&format!("{{{base},\"check\":\"structure\",\"draws\":0}}")).is_err());
        assert!(parse(&format!("{{{base},\"draws\":3}}")).is_err());
        assert!(parse(&format!("{{{base},\"check\":\"exact\"}}")).is_err());
        assert!(parse(&format!("{{{base},\"from_test\":\"m::t\"}}")).is_ok());
        assert!(parse(&format!("{{{base},\"from_test\":[\"m::t\",\"m::u\"]}}")).is_ok());
        assert!(parse(&format!("{{{base},\"from_test\":[1]}}")).is_err());
    }

    #[test]
    fn files_are_text_or_bytes() {
        let case = parse(
            r#"{"id":"a","op":"o","input":1,"files":{"x.toml":"k = 1","d/y.bin":{"b64":"/w=="}}}"#,
        )
        .unwrap();
        let files = case.files.unwrap();
        assert!(matches!(files["x.toml"], FileBody::Text(_)));
        assert!(matches!(files["d/y.bin"], FileBody::Bytes { .. }));
    }

    fn run_case(line: &str) -> Result<Value, String> {
        let _one_at_a_time = serial();
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let runner = Runner::new(repo.canonicalize().unwrap())?;
        runner.run(&parse(line)?)
    }

    #[test]
    fn a_case_gets_its_providers_and_puts_them_back_in_the_result() {
        let line = run_case(
            r#"{"id":"t","op":"harness.echo","input":["{{base}}","{{base2}}","{{dead}}","{{dir}}"],
                "script":{"rules":[]},"script2":{"rules":[]}}"#,
        )
        .unwrap();
        assert_eq!(
            line,
            json!({"id":"t","ok":["{{base}}","{{base2}}","{{dead}}","{{dir}}"],
                   "requests":[],"requests2":[]})
        );
    }

    #[test]
    fn a_case_without_a_script_has_no_requests_and_no_base() {
        let line = run_case(r#"{"id":"t","op":"harness.echo","input":1}"#).unwrap();
        assert_eq!(line, json!({"id":"t","ok":1}));
        let err = run_case(r#"{"id":"t","op":"harness.echo","input":"{{base}}"}"#).unwrap_err();
        assert!(err.contains("without the script"), "{err}");
        let err =
            run_case(r#"{"id":"t","op":"harness.echo","input":"{{base2}}","script":{"rules":[]}}"#)
                .unwrap_err();
        assert!(err.contains("without the script"), "{err}");
    }

    #[test]
    fn an_unknown_op_is_named() {
        let err = run_case(r#"{"id":"t","op":"no.such_op","input":1}"#).unwrap_err();
        assert!(err.contains("unknown op \"no.such_op\""), "{err}");
    }

    #[test]
    fn files_are_written_with_their_placeholders_filled() {
        let line = run_case(
            r#"{"id":"t","op":"probe.read_file","input":"{{dir}}/a/b.toml","script":{"rules":[]},
                "files":{"a/b.toml":"x = \"{{base}}\"\n"}}"#,
        )
        .unwrap();
        let bytes: Vec<u8> = line["ok"]
            .as_array()
            .unwrap()
            .iter()
            .map(|b| u8::try_from(b.as_u64().unwrap()).unwrap())
            .collect();
        let held = String::from_utf8(bytes).unwrap();
        assert!(held.starts_with("x = \"http://127.0.0.1:"), "{held}");
        assert!(held.ends_with("\"\n"), "{held}");
        let line = run_case(
            r#"{"id":"t","op":"probe.read_file","input":"{{dir}}/c.bin",
                "files":{"c.bin":{"b64":"/wA="}}}"#,
        )
        .unwrap();
        assert_eq!(line["ok"], json!([255, 0]));
    }

    #[test]
    fn the_environment_is_the_cases_own_and_comes_back() {
        let _one_at_a_time = serial();
        // SAFETY: every test that changes the environment holds `serial()`, and this one does.
        unsafe { env::set_var("HTTP_PROXY", "http://proxy.invalid:1") };
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let runner = Runner::new(repo.canonicalize().unwrap()).unwrap();
        let case = parse(
            r#"{"id":"t","op":"probe.env","input":["HTTPS_PROXY","HTTP_PROXY","LLM_GOLDEN_PROBE"],
                "script":{"rules":[]},
                "env":{"HTTPS_PROXY":"{{base}}","LLM_GOLDEN_PROBE":"v"}}"#,
        )
        .unwrap();
        let line = runner.run(&case).unwrap();
        assert_eq!(line["ok"], json!(["{{base}}", null, "v"]));
        assert_eq!(
            env::var("HTTP_PROXY").as_deref(),
            Ok("http://proxy.invalid:1")
        );
        assert!(env::var_os("HTTPS_PROXY").is_none());
        assert!(env::var_os("LLM_GOLDEN_PROBE").is_none());
        // SAFETY: as above.
        unsafe { env::remove_var("HTTP_PROXY") };
    }

    #[test]
    fn a_null_value_unsets_a_variable_and_the_machines_value_comes_back() {
        let _one_at_a_time = serial();
        // SAFETY: every test that changes the environment holds `serial()`, and this one does.
        unsafe {
            env::set_var("LLM_GOLDEN_PROBE", "machine");
            env::set_var("LLM_GOLDEN_PROBE_EMPTY", "machine");
            env::remove_var("LLM_GOLDEN_PROBE_ABSENT");
        }
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let runner = Runner::new(repo.canonicalize().unwrap()).unwrap();
        let case = parse(
            r#"{"id":"t","op":"probe.env",
                "input":["LLM_GOLDEN_PROBE","LLM_GOLDEN_PROBE_EMPTY","LLM_GOLDEN_PROBE_ABSENT"],
                "env":{"LLM_GOLDEN_PROBE":null,"LLM_GOLDEN_PROBE_EMPTY":"","LLM_GOLDEN_PROBE_ABSENT":null}}"#,
        )
        .unwrap();
        let line = runner.run(&case).unwrap();
        assert_eq!(line["ok"], json!([null, "", null]));
        assert_eq!(env::var("LLM_GOLDEN_PROBE").as_deref(), Ok("machine"));
        assert_eq!(env::var("LLM_GOLDEN_PROBE_EMPTY").as_deref(), Ok("machine"));
        assert!(env::var_os("LLM_GOLDEN_PROBE_ABSENT").is_none());
        // SAFETY: as above.
        unsafe {
            env::remove_var("LLM_GOLDEN_PROBE");
            env::remove_var("LLM_GOLDEN_PROBE_EMPTY");
        }
    }

    #[test]
    fn the_working_directory_is_repo_relative_and_comes_back() {
        let before = env::current_dir().unwrap();
        let line = run_case(r#"{"id":"t","op":"probe.cwd","input":null,"cwd":"tools"}"#).unwrap();
        let repo = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let expected = repo.join("tools").canonicalize().unwrap();
        assert_eq!(line["ok"], json!(expected.to_string_lossy()));
        assert_eq!(env::current_dir().unwrap(), before);
    }

    #[test]
    fn a_structure_case_lists_its_distinct_outcomes() {
        let line =
            run_case(r#"{"id":"t","op":"probe.cycle","input":null,"check":"structure","draws":7}"#)
                .unwrap();
        assert_eq!(line, json!({"id":"t","outcomes":[0,1,2],"draws":7}));
    }

    #[test]
    fn an_error_outcome_is_written_with_the_fields_it_has() {
        let line = run_case(
            r#"{"id":"t","op":"harness.error","input":{"kind":"Timeout","text":"took too long"}}"#,
        )
        .unwrap();
        assert_eq!(
            line,
            json!({"id":"t","error":{"kind":"Timeout","text":"took too long"}})
        );
        let line = run_case(
            r#"{"id":"t","op":"harness.error","input":{"kind":"Toml","text_prefix":"bad toml: "}}"#,
        )
        .unwrap();
        assert_eq!(
            line,
            json!({"id":"t","error":{"kind":"Toml","text_prefix":"bad toml: "}})
        );
    }
}
