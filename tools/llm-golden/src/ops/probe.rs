// SPDX-License-Identifier: MIT
//! Ops that only the generator's own tests use, to observe what a run set up around an op.

use std::env;
use std::fs;
use std::sync::atomic::{AtomicUsize, Ordering};

use serde_json::{Value, json};

use crate::case::{Case, Ctx, Outcome};

pub fn run(op: &str, case: &Case, _ctx: &mut Ctx) -> Option<Outcome> {
    let input = &case.input;
    match op {
        // The bytes of the file at the path in the input.
        "probe.read_file" => {
            let bytes = fs::read(input.as_str().unwrap()).unwrap();
            Some(Outcome::ok(json!(bytes)))
        }
        // The values of the environment variables named in the input, `null` for unset.
        "probe.env" => {
            let names = input.as_array().unwrap();
            let values = names
                .iter()
                .map(|name| env::var(name.as_str().unwrap()).map_or(Value::Null, Value::from));
            Some(Outcome::ok(Value::Array(values.collect())))
        }
        "probe.cwd" => Some(Outcome::ok(json!(
            env::current_dir().unwrap().to_string_lossy()
        ))),
        // 0, 1, 2, 0, 1, 2, …
        "probe.cycle" => {
            static NEXT: AtomicUsize = AtomicUsize::new(0);
            Some(Outcome::ok(json!(NEXT.fetch_add(1, Ordering::Relaxed) % 3)))
        }
        _ => None,
    }
}
