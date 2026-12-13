// SPDX-License-Identifier: MIT
//! The ops: each runs one upstream item (or a harness check) on a case's input.

mod dep_url;
mod harness;
#[cfg(test)]
mod probe;

use crate::case::{Case, Ctx, Outcome};

/// Runs `op` on `case.input` (placeholders already substituted); `None` when no area knows `op`.
pub fn dispatch(op: &str, case: &Case, ctx: &mut Ctx) -> Option<Outcome> {
    #[cfg(test)]
    if let Some(outcome) = probe::run(op, case, ctx) {
        return Some(outcome);
    }
    harness::run(op, case, ctx).or_else(|| dep_url::run(op, case, ctx))
}
