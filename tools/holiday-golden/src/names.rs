// SPDX-License-Identifier: MIT
//! The names of the crates' enums, read through serde, which is how upstream turns a request's
//! codes into them.

use std::fmt;

use serde::de::{DeserializeOwned, Deserializer, Error, Visitor};
use serde::forward_to_deserialize_any;

/// Stops with the variant names of the enum that is asked for.
struct Variants;

#[derive(Debug)]
struct Asked(&'static [&'static str]);

impl fmt::Display for Asked {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:?}", self.0)
    }
}

impl std::error::Error for Asked {}

impl Error for Asked {
    fn custom<T: fmt::Display>(_: T) -> Self {
        Asked(&[])
    }
}

impl<'de> Deserializer<'de> for Variants {
    type Error = Asked;

    fn deserialize_any<V: Visitor<'de>>(self, _: V) -> Result<V::Value, Asked> {
        Err(Asked(&[]))
    }

    fn deserialize_enum<V: Visitor<'de>>(
        self,
        _: &'static str,
        variants: &'static [&'static str],
        _: V,
    ) -> Result<V::Value, Asked> {
        Err(Asked(variants))
    }

    forward_to_deserialize_any! {
        bool i8 i16 i32 i64 u8 u16 u32 u64 f32 f64 char str string bytes byte_buf option unit
        unit_struct newtype_struct seq tuple tuple_struct map struct identifier ignored_any
    }
}

/// The value named `name`, as `serde_json` reads it from a string.
pub fn parse<T: DeserializeOwned>(name: &str) -> Option<T> {
    serde_json::from_value(serde_json::Value::String(name.to_owned())).ok()
}

/// Every name that parses to a `T`, an enum of unit variants, in byte order. Each must be what
/// `T`'s Debug prints.
pub fn names<T: DeserializeOwned + fmt::Debug>() -> Result<Vec<&'static str>, String> {
    let mut names = match T::deserialize(Variants) {
        Err(Asked(names)) if !names.is_empty() => names.to_vec(),
        _ => return Err("not an enum".to_owned()),
    };
    names.sort_unstable();
    for name in &names {
        let value: Option<T> = parse(name);
        if value.map(|v| format!("{v:?}")).as_deref() != Some(*name) {
            return Err(format!("{name:?} does not parse to itself"));
        }
    }
    Ok(names)
}

#[cfg(test)]
mod tests {
    use super::*;
    use py_holidays_rs::{CountryCode, SubDivision};

    #[test]
    fn every_name_is_listed_once_in_byte_order() {
        let countries = names::<CountryCode>().unwrap();
        assert!(countries.windows(2).all(|w| w[0] < w[1]));
        assert!(countries.contains(&"TW") && !countries.contains(&"XX"));
        let regions = names::<SubDivision>().unwrap();
        assert!(regions.windows(2).all(|w| w[0] < w[1]));
        assert!(regions.contains(&"National") && regions.contains(&"_1"));
        assert!(names::<String>().is_err());
    }
}
