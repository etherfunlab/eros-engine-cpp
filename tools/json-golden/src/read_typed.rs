// SPDX-License-Identifier: MIT
//! `read.typed`: request bodies read into probe types the way axum's `Json<T>` extractor reads
//! them, one probe for each derive pattern upstream's request bodies use (plain fields, `Option`,
//! `default`, `default = "…"`, `rename`, `alias`, `deny_unknown_fields`, `rename_all` on a unit
//! enum, external tagging with data, untagged enums, internal tagging, `flatten`, nested structs,
//! sequences, maps, `Value` and `Uuid`).
//!
//! Each line is `{"id", "probe", "text" | "hex" | "spaces", "content_type", "result", "status",
//! "body"}`:
//! - the body is the text, the bytes given in hex, or that many spaces; `content_type` is the
//!   header sent (null for none);
//! - `result` is what `serde_path_to_error::deserialize` over `Deserializer::from_slice` then
//!   `end()` gives, as axum's `Json::from_bytes` runs them: `{"ok": <Debug of the value>}` or
//!   `{"err": {"display", "inner", "category"}}`, where `display` is serde_path_to_error's Display
//!   (the path, then the serde_json error), `inner` the serde_json error's Display, and `category`
//!   its class; null when axum rejects the request before reading the body;
//! - `status` and `body` are axum 0.8.9's response to `Json::<T>::from_request`: null for an
//!   accepted body, else the rejection's status and plain-text body.

use std::collections::BTreeMap;
use std::fmt::Debug;

use axum::Json;
use axum::body::Body;
use axum::extract::FromRequest;
use axum::http::Request;
use axum::response::IntoResponse;
use http_body_util::BodyExt;
use serde::Deserialize;
use serde::de::DeserializeOwned;
use serde_json::{Value, json};
use uuid::Uuid;

use crate::digest::hex;
use crate::read_value::category;

/// Required fields of each scalar kind.
#[derive(Debug, Deserialize)]
#[allow(dead_code, reason = "read for Debug only")]
struct Plain {
    name: String,
    count: u32,
    flag: bool,
}

fn default_level() -> u32 {
    7
}

/// `default`, `default = "…"`, `rename` with `alias`, and an `Option` without `default`.
#[derive(Debug, Deserialize)]
#[allow(dead_code, reason = "read for Debug only")]
struct Defaults {
    #[serde(default)]
    note: Option<String>,
    tags: Option<Vec<String>>,
    #[serde(default)]
    limit: u64,
    #[serde(default = "default_level")]
    level: u32,
    #[serde(rename = "type", alias = "kind", default)]
    kind: Option<String>,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
#[allow(dead_code, reason = "read for Debug only")]
struct StrictOne {
    only: Option<String>,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
#[allow(dead_code, reason = "read for Debug only")]
struct StrictTwo {
    x: Option<u32>,
    y: Option<u32>,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
#[allow(dead_code, reason = "read for Debug only")]
struct StrictThree {
    #[serde(default)]
    a: Option<String>,
    #[serde(default)]
    b: Option<u32>,
    #[serde(default)]
    c: Option<bool>,
}

/// A `rename_all = "snake_case"` enum, externally tagged, with a newtype variant.
#[derive(Debug, Deserialize)]
#[serde(rename_all = "snake_case")]
#[allow(dead_code, reason = "read for Debug only")]
enum Clothing {
    FullNaked,
    HalfNaked,
    Custom(String),
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
#[allow(dead_code, reason = "read for Debug only")]
struct Sides {
    #[serde(default)]
    active: Option<Clothing>,
    #[serde(default)]
    passive: Option<Clothing>,
}

#[derive(Debug, Deserialize)]
#[serde(untagged)]
#[allow(dead_code, reason = "read for Debug only")]
enum Remain {
    Flag(bool),
    Sides(Sides),
}

#[derive(Debug, Deserialize)]
#[allow(dead_code, reason = "read for Debug only")]
struct Inner {
    x: u32,
    #[serde(default)]
    y: Option<String>,
}

/// Nesting: the paths of serde_path_to_error.
#[derive(Debug, Deserialize)]
#[allow(dead_code, reason = "read for Debug only")]
struct Outer {
    inner: Inner,
    #[serde(default)]
    items: Vec<Inner>,
    #[serde(default)]
    clothing: Option<Clothing>,
    #[serde(default)]
    clothes: Option<Vec<Clothing>>,
    #[serde(default)]
    remain: Option<Remain>,
    #[serde(default)]
    meta: Option<Value>,
    #[serde(default)]
    id: Option<Uuid>,
    #[serde(default)]
    labels: Option<BTreeMap<String, u32>>,
}

/// A unit enum read inside a tagged variant.
#[derive(Debug, Deserialize)]
#[serde(rename_all = "snake_case")]
#[allow(dead_code, reason = "read for Debug only")]
enum Item {
    Flower,
    Chocolate,
}

/// Internal tagging, shaped as upstream's `UserAction`: struct and unit variants, an aliased
/// variant, a `u8`.
#[derive(Debug, Deserialize)]
#[serde(tag = "type", rename_all = "snake_case")]
#[allow(dead_code, reason = "read for Debug only")]
enum Action {
    Give {
        item: Item,
        #[serde(default)]
        name: Option<String>,
        quantity: u8,
    },
    Kiss,
    #[serde(alias = "ask_for_dance")]
    DanceTogether {
        #[serde(default)]
        style: Option<String>,
        #[serde(default)]
        name: Option<String>,
    },
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "snake_case")]
#[allow(dead_code, reason = "read for Debug only")]
enum Kind {
    Give,
    Kiss,
}

#[derive(Debug, Deserialize)]
#[serde(rename_all = "snake_case")]
#[allow(dead_code, reason = "read for Debug only")]
enum Response {
    Accept,
    Refuse,
}

/// The flattened part of `View`, shaped as upstream's `UserActionDto`.
#[derive(Debug, Deserialize)]
#[allow(dead_code, reason = "read for Debug only")]
struct ActionDto {
    #[serde(rename = "type")]
    kind: Kind,
    #[serde(default)]
    item: Option<Item>,
    #[serde(rename = "kind", default)]
    item_kind: Option<String>,
    #[serde(default)]
    name: Option<String>,
    #[serde(default)]
    quantity: Option<u8>,
}

/// `flatten`, shaped as upstream's `UserActionView`.
#[derive(Debug, Deserialize)]
#[allow(dead_code, reason = "read for Debug only")]
struct View {
    #[serde(flatten)]
    action: ActionDto,
    #[serde(default)]
    response: Option<Response>,
}

/// Where errors of an internally tagged enum and of a flattened struct are placed when they are
/// nested.
#[derive(Debug, Deserialize)]
#[allow(dead_code, reason = "read for Debug only")]
struct Holder {
    #[serde(default)]
    action: Option<Action>,
    #[serde(default)]
    actions: Vec<Action>,
    #[serde(default)]
    view: Option<View>,
    #[serde(default)]
    n: u32,
}

enum Input {
    Text(String),
    Bytes(Vec<u8>),
    Spaces(usize),
}

struct Case {
    id: &'static str,
    probe: &'static str,
    input: Input,
    content_type: Option<&'static str>,
}

fn case(id: &'static str, probe: &'static str, text: impl Into<String>) -> Case {
    Case {
        id,
        probe,
        input: Input::Text(text.into()),
        content_type: Some("application/json"),
    }
}

fn cases() -> Vec<Case> {
    let mut cases = vec![
        // Plain.
        case("plain.ok", "Plain", r#"{"name":"a","count":3,"flag":true}"#),
        case(
            "plain.reordered_and_unknown",
            "Plain",
            r#"{"flag":false,"zz":[1e400,"\ud800"],"count":0,"name":""}"#,
        ),
        case("plain.from_sequence", "Plain", r#"["a",3,true]"#),
        case("plain.sequence_too_short", "Plain", r#"["a",3]"#),
        case("plain.sequence_too_long", "Plain", r#"["a",3,true,4]"#),
        case("plain.sequence_trailing_comma", "Plain", r#"["a",3,true,]"#),
        case(
            "plain.missing_field",
            "Plain",
            r#"{"name":"a","flag":true}"#,
        ),
        case(
            "plain.missing_field_spaces",
            "Plain",
            "{\"name\":\"a\",\"flag\":true }  ",
        ),
        case(
            "plain.duplicate_field",
            "Plain",
            r#"{"name":"a","name":"b","count":1,"flag":true}"#,
        ),
        case(
            "plain.duplicate_field_last",
            "Plain",
            r#"{"count":1,"flag":true,"name":"a","name" }"#,
        ),
        case(
            "plain.wrong_type_string",
            "Plain",
            r#"{"name":5,"count":1,"flag":true}"#,
        ),
        case(
            "plain.wrong_type_count",
            "Plain",
            r#"{"name":"a","count":"5","flag":true}"#,
        ),
        case(
            "plain.negative_count",
            "Plain",
            r#"{"name":"a","count":-1,"flag":true}"#,
        ),
        case(
            "plain.count_too_big",
            "Plain",
            r#"{"name":"a","count":4294967296,"flag":true}"#,
        ),
        case(
            "plain.count_float",
            "Plain",
            r#"{"name":"a","count":1.0,"flag":true}"#,
        ),
        case(
            "plain.count_negative_zero",
            "Plain",
            r#"{"name":"a","count":-0,"flag":true}"#,
        ),
        case(
            "plain.flag_null",
            "Plain",
            r#"{"name":"a","count":1,"flag":null}"#,
        ),
        case(
            "plain.flag_object",
            "Plain",
            r#"{"name":"a","count":1,"flag":{}}"#,
        ),
        case("plain.not_an_object", "Plain", r#""text""#),
        case("plain.null", "Plain", "null"),
        case(
            "plain.type_error_before_syntax_error",
            "Plain",
            r#"{"name":1,"count":@}"#,
        ),
        case(
            "plain.syntax_error_first",
            "Plain",
            r#"{"name":"a","count":@,"flag":1}"#,
        ),
        case("plain.empty_body", "Plain", ""),
        case(
            "plain.trailing_characters",
            "Plain",
            r#"{"name":"a","count":1,"flag":true} x"#,
        ),
        case(
            "plain.trailing_comma",
            "Plain",
            r#"{"name":"a","count":1,"flag":true,}"#,
        ),
        case("plain.missing_colon", "Plain", r#"{"name" "a"}"#),
        case("plain.key_not_string", "Plain", r#"{"name":"a",1:2}"#),
        case("plain.eof_in_object", "Plain", r#"{"name":"a","count":1"#),
        case(
            "plain.string_escape_error",
            "Plain",
            r#"{"name":"\x","count":1,"flag":true}"#,
        ),
        case(
            "plain.string_with_escapes",
            "Plain",
            "{\"name\":\"tab\\t\\u00e9\\u200b\u{301}\",\"count\":1,\"flag\":true}",
        ),
        case(
            "plain.multiline",
            "Plain",
            "{\n  \"name\": \"a\",\n  \"count\": \"x\"\n}",
        ),
        // Defaults.
        case("defaults.empty", "Defaults", "{}"),
        case(
            "defaults.all",
            "Defaults",
            r#"{"note":"n","tags":["a","b"],"limit":9,"level":1,"type":"t"}"#,
        ),
        case("defaults.alias", "Defaults", r#"{"kind":"k"}"#),
        case(
            "defaults.alias_and_name",
            "Defaults",
            r#"{"type":"t","kind":"k"}"#,
        ),
        case(
            "defaults.note_null",
            "Defaults",
            r#"{"note":null,"tags":null}"#,
        ),
        case("defaults.limit_null", "Defaults", r#"{"limit":null}"#),
        case("defaults.tag_wrong_type", "Defaults", r#"{"tags":["a",2]}"#),
        case(
            "defaults.tags_not_a_sequence",
            "Defaults",
            r#"{"tags":"a"}"#,
        ),
        case(
            "defaults.tags_trailing_comma",
            "Defaults",
            r#"{"tags":["a",]}"#,
        ),
        case(
            "defaults.tags_missing_comma",
            "Defaults",
            r#"{"tags":["a" "b"]}"#,
        ),
        case("defaults.tags_eof", "Defaults", r#"{"tags":["a","#),
        // deny_unknown_fields.
        case(
            "strict_one.unknown",
            "StrictOne",
            r#"{"only":"x","other":1}"#,
        ),
        case("strict_one.unknown_spaces", "StrictOne", "{\"other\" : 1}"),
        case("strict_two.unknown", "StrictTwo", r#"{"z":1}"#),
        case(
            "strict_three.unknown",
            "StrictThree",
            r#"{"a":"x","d\n":1}"#,
        ),
        case("strict_three.ok", "StrictThree", r#"{"c":false}"#),
        case(
            "strict_three.unknown_after_error_free_value",
            "StrictThree",
            r#"{"b":1,"zz":[1,}"#,
        ),
        // Clothing.
        case("clothing.unit", "Clothing", r#""full_naked""#),
        case("clothing.unit_as_map", "Clothing", r#"{"half_naked":null}"#),
        case("clothing.newtype", "Clothing", r#"{"custom":"jeans"}"#),
        case("clothing.unknown_variant", "Clothing", r#""FullNaked""#),
        case(
            "clothing.unknown_variant_in_map",
            "Clothing",
            r#"{"other":null}"#,
        ),
        case(
            "clothing.unknown_variant_raw_text",
            "Clothing",
            "\"a\\tb\u{e9}\u{200b}\"",
        ),
        case("clothing.newtype_as_string", "Clothing", r#""custom""#),
        case(
            "clothing.newtype_wrong_payload",
            "Clothing",
            r#"{"custom":5}"#,
        ),
        case(
            "clothing.unit_with_payload",
            "Clothing",
            r#"{"full_naked":5}"#,
        ),
        case(
            "clothing.map_with_two_keys",
            "Clothing",
            r#"{"full_naked":null,"half_naked":null}"#,
        ),
        case("clothing.map_unclosed", "Clothing", r#"{"full_naked":null"#),
        case("clothing.empty_map", "Clothing", "{}"),
        case("clothing.number", "Clothing", "5"),
        case("clothing.map_key_not_string", "Clothing", "{5:null}"),
        case(
            "clothing.map_missing_colon",
            "Clothing",
            r#"{"custom" "x"}"#,
        ),
        // Untagged.
        case("remain.flag", "Remain", "true"),
        case(
            "remain.sides",
            "Remain",
            r#"{"active":"full_naked","passive":{"custom":"x"}}"#,
        ),
        case("remain.number", "Remain", "5"),
        case("remain.unknown_side", "Remain", r#"{"other":"full_naked"}"#),
        case(
            "remain.duplicate_side",
            "Remain",
            r#"{"active":"full_naked","active":"half_naked"}"#,
        ),
        case(
            "remain.syntax_error_inside",
            "Remain",
            r#"{"active":"full_naked",}"#,
        ),
        case(
            "remain.out_of_range_inside",
            "Remain",
            r#"{"active":1e400}"#,
        ),
        case(
            "remain.lone_surrogate_inside",
            "Remain",
            r#"{"x":"\ud800"}"#,
        ),
        case(
            "remain.raw_value_key_is_content",
            "Remain",
            r#"{"$serde_json::private::RawValue":"[1]"}"#,
        ),
        // Outer: paths.
        case(
            "outer.ok",
            "Outer",
            r#"{"inner":{"x":1},"items":[{"x":2,"y":"b"}],"clothing":"half_naked","clothes":["full_naked",{"custom":"c"}],"remain":false,"meta":{"b":[1,2.5,-0.0,1e-7],"a":{"$serde_json::private::RawValue":"{\"z\":1}"}},"id":"67E55044-10B1-426F-9247-BB680E5FE0C8","labels":{"b":2,"a":1}}"#,
        ),
        case("outer.inner_missing", "Outer", r#"{"items":[]}"#),
        case("outer.inner_field_missing", "Outer", r#"{"inner":{}}"#),
        case("outer.inner_field_wrong", "Outer", r#"{"inner":{"x":"1"}}"#),
        case(
            "outer.inner_duplicate",
            "Outer",
            r#"{"inner":{"x":1,"x":2}}"#,
        ),
        case(
            "outer.inner_trailing_comma",
            "Outer",
            r#"{"inner":{"x":1,}}"#,
        ),
        case(
            "outer.inner_missing_comma",
            "Outer",
            r#"{"inner":{"x":1 "y":"a"}}"#,
        ),
        case("outer.inner_missing_colon", "Outer", r#"{"inner":{"x" 1}}"#),
        case(
            "outer.inner_key_escape_error",
            "Outer",
            r#"{"inner":{"\x":1}}"#,
        ),
        case(
            "outer.items_element_wrong",
            "Outer",
            r#"{"inner":{"x":1},"items":[{"x":1},{"x":true}]}"#,
        ),
        case(
            "outer.items_element_missing_field",
            "Outer",
            r#"{"inner":{"x":1},"items":[{"x":1},{}]}"#,
        ),
        case(
            "outer.items_trailing_comma",
            "Outer",
            r#"{"inner":{"x":1},"items":[{"x":1},]}"#,
        ),
        case(
            "outer.items_missing_comma",
            "Outer",
            r#"{"inner":{"x":1},"items":[{"x":1} {"x":2}]}"#,
        ),
        case(
            "outer.items_not_sequence",
            "Outer",
            r#"{"inner":{"x":1},"items":{}}"#,
        ),
        case(
            "outer.items_struct_from_sequence_too_long",
            "Outer",
            r#"{"inner":{"x":1},"items":[[1,"a",3]]}"#,
        ),
        case(
            "outer.items_struct_from_sequence_too_short",
            "Outer",
            r#"{"inner":{"x":1},"items":[[]]}"#,
        ),
        case(
            "outer.clothing_unknown",
            "Outer",
            r#"{"inner":{"x":1},"clothing":"nope"}"#,
        ),
        case(
            "outer.clothing_unit_with_payload",
            "Outer",
            r#"{"inner":{"x":1},"clothing":{"full_naked":1}}"#,
        ),
        case(
            "outer.clothing_newtype_as_string",
            "Outer",
            r#"{"inner":{"x":1},"clothing":"custom"}"#,
        ),
        case(
            "outer.clothing_newtype_as_string_then_more",
            "Outer",
            r#"{"inner":{"x":1},"clothing":"custom" , "id":null}"#,
        ),
        case(
            "outer.clothing_two_keys",
            "Outer",
            r#"{"inner":{"x":1},"clothing":{"custom":"a","x":1}}"#,
        ),
        case(
            "outer.clothes_element_unknown",
            "Outer",
            r#"{"inner":{"x":1},"clothes":["full_naked","x"]}"#,
        ),
        case(
            "outer.clothes_newtype_as_string_in_sequence",
            "Outer",
            r#"{"inner":{"x":1},"clothes":["custom", "full_naked"]}"#,
        ),
        case(
            "outer.clothes_newtype_as_string_last",
            "Outer",
            r#"{"inner":{"x":1},"clothes":["custom" ]}"#,
        ),
        case(
            "outer.remain_mismatch",
            "Outer",
            r#"{"inner":{"x":1},"remain":5}"#,
        ),
        case(
            "outer.remain_mismatch_spaces",
            "Outer",
            "{\"inner\":{\"x\":1},\"remain\":5 }",
        ),
        case(
            "outer.remain_mismatch_then_more",
            "Outer",
            r#"{"inner":{"x":1},"remain":{"x":1}, "id":null}"#,
        ),
        case(
            "outer.remain_syntax_inside",
            "Outer",
            r#"{"inner":{"x":1},"remain":{"active":@}}"#,
        ),
        case(
            "outer.remain_null",
            "Outer",
            r#"{"inner":{"x":1},"remain":null}"#,
        ),
        case(
            "outer.meta_nested_error",
            "Outer",
            r#"{"inner":{"x":1},"meta":{"a":[1,{"b":tru}]}}"#,
        ),
        case(
            "outer.meta_nested_trailing_comma",
            "Outer",
            r#"{"inner":{"x":1},"meta":{"a":[1,]}}"#,
        ),
        case(
            "outer.meta_nested_key_error",
            "Outer",
            r#"{"inner":{"x":1},"meta":{"a":{"b":1,}}}"#,
        ),
        case(
            "outer.meta_raw_value_inner_error",
            "Outer",
            r#"{"inner":{"x":1},"meta":{"a":{"$serde_json::private::RawValue":"[1,"}}}"#,
        ),
        case(
            "outer.meta_raw_value_not_a_string",
            "Outer",
            r#"{"inner":{"x":1},"meta":{"$serde_json::private::RawValue":5}}"#,
        ),
        case(
            "outer.meta_raw_value_then_key",
            "Outer",
            r#"{"inner":{"x":1},"meta":{"$serde_json::private::RawValue":"1","b":2}}"#,
        ),
        case("outer.id_bad", "Outer", r#"{"inner":{"x":1},"id":"abc"}"#),
        case(
            "outer.id_bad_group",
            "Outer",
            r#"{"inner":{"x":1},"id":"67e55044-10b1-426f-9247-bb680e5fe0c"}"#,
        ),
        case(
            "outer.id_not_a_string",
            "Outer",
            r#"{"inner":{"x":1},"id":1}"#,
        ),
        case(
            "outer.id_braced",
            "Outer",
            r#"{"inner":{"x":1},"id":"{67e55044-10b1-426f-9247-bb680e5fe0c8}"}"#,
        ),
        case(
            "outer.labels_value_wrong",
            "Outer",
            r#"{"inner":{"x":1},"labels":{"a":1,"b":"2"}}"#,
        ),
        case(
            "outer.labels_duplicate_last_wins",
            "Outer",
            r#"{"inner":{"x":1},"labels":{"a":1,"a":2}}"#,
        ),
        case(
            "outer.labels_trailing_comma",
            "Outer",
            r#"{"inner":{"x":1},"labels":{"a":1,}}"#,
        ),
        case(
            "outer.trailing_comma_at_root",
            "Outer",
            r#"{"inner":{"x":1},}"#,
        ),
        case(
            "outer.missing_comma_at_root",
            "Outer",
            r#"{"inner":{"x":1} "id":null}"#,
        ),
        case(
            "outer.missing_colon_at_root",
            "Outer",
            r#"{"inner" {"x":1}}"#,
        ),
        // Internal tagging.
        case(
            "action.give",
            "Action",
            r#"{"type":"give","item":"flower","quantity":2}"#,
        ),
        case(
            "action.tag_not_first",
            "Action",
            r#"{"item":"flower","quantity":2,"type":"give","name":"rose"}"#,
        ),
        case("action.unit", "Action", r#"{"type":"kiss"}"#),
        case(
            "action.unit_with_other_fields",
            "Action",
            r#"{"type":"kiss","x":[1,{"y":null}]}"#,
        ),
        case(
            "action.alias",
            "Action",
            r#"{"type":"ask_for_dance","style":"tango"}"#,
        ),
        case(
            "action.missing_tag",
            "Action",
            r#"{"item":"flower","quantity":2}"#,
        ),
        case(
            "action.missing_tag_spaces",
            "Action",
            "{\"item\":\"flower\" }  ",
        ),
        case("action.empty_object", "Action", "{}"),
        case(
            "action.unknown_tag",
            "Action",
            r#"{"item":"flower","type":"fly"}"#,
        ),
        case("action.tag_not_a_string", "Action", r#"{"type":5}"#),
        case("action.tag_null", "Action", r#"{"type":null}"#),
        case(
            "action.duplicate_tag",
            "Action",
            r#"{"type":"kiss","type":"give"}"#,
        ),
        case(
            "action.unknown_field_out_of_range",
            "Action",
            r#"{"type":"kiss","zz":1e400}"#,
        ),
        case(
            "action.unknown_field_lone_surrogate",
            "Action",
            r#"{"type":"give","zz":"\ud800","item":"flower","quantity":1}"#,
        ),
        case(
            "action.unknown_field_syntax_error",
            "Action",
            r#"{"type":"kiss","zz":[1,]}"#,
        ),
        case(
            "action.unknown_field_raw_value_key",
            "Action",
            r#"{"type":"kiss","zz":{"$serde_json::private::RawValue":"[1"}}"#,
        ),
        case(
            "action.wrong_field_type",
            "Action",
            r#"{"type":"give","item":"flower","quantity":"2"}"#,
        ),
        case(
            "action.quantity_too_big",
            "Action",
            r#"{"type":"give","item":"flower","quantity":300}"#,
        ),
        case(
            "action.quantity_negative",
            "Action",
            r#"{"type":"give","item":"flower","quantity":-1}"#,
        ),
        case(
            "action.quantity_float",
            "Action",
            r#"{"type":"give","item":"flower","quantity":1.5}"#,
        ),
        case(
            "action.quantity_null",
            "Action",
            r#"{"type":"give","item":"flower","quantity":null}"#,
        ),
        case(
            "action.name_object",
            "Action",
            r#"{"type":"give","item":"flower","quantity":1,"name":{}}"#,
        ),
        case(
            "action.unknown_item",
            "Action",
            r#"{"type":"give","item":"stone","quantity":1}"#,
        ),
        case(
            "action.missing_field",
            "Action",
            r#"{"type":"give","item":"flower"}"#,
        ),
        case(
            "action.duplicate_field",
            "Action",
            r#"{"type":"give","item":"flower","item":"chocolate","quantity":1}"#,
        ),
        case("action.not_an_object", "Action", r#""kiss""#),
        case("action.null", "Action", "null"),
        case("action.unclosed", "Action", r#"{"type":"kiss""#),
        // Internal tagging, nested.
        case(
            "holder.action",
            "Holder",
            r#"{"action":{"type":"kiss"},"n":1}"#,
        ),
        case(
            "holder.action_wrong_field_type",
            "Holder",
            r#"{"action":{"type":"give","item":"flower","quantity":"2"} ,"n":1}"#,
        ),
        case(
            "holder.action_missing_field_last",
            "Holder",
            r#"{"action":{"type":"give","item":"flower"} }"#,
        ),
        case(
            "holder.action_missing_tag",
            "Holder",
            r#"{"action":{"item":"flower"},"n":1}"#,
        ),
        case(
            "holder.action_unknown_tag",
            "Holder",
            r#"{"action":{"type":"fly"}}"#,
        ),
        case(
            "holder.action_out_of_range",
            "Holder",
            r#"{"action":{"type":"kiss","zz":-1e400}}"#,
        ),
        case(
            "holder.actions_element_wrong",
            "Holder",
            r#"{"actions":[{"type":"kiss"},{"type":"give"} , {"type":"kiss"}]}"#,
        ),
        case(
            "holder.actions_last_wrong",
            "Holder",
            r#"{"actions":[{"type":"give"} ]}"#,
        ),
        // Flatten.
        case(
            "view.ok",
            "View",
            r#"{"type":"give","item":"flower","quantity":2,"response":"accept"}"#,
        ),
        case(
            "view.response_first",
            "View",
            r#"{"response":"refuse","kind":"gift","type":"kiss"}"#,
        ),
        case("view.no_response", "View", r#"{"type":"kiss"}"#),
        case(
            "view.null_response",
            "View",
            r#"{"type":"kiss","response":null}"#,
        ),
        case(
            "view.missing_type",
            "View",
            r#"{"name":"x","response":"accept"}"#,
        ),
        case("view.missing_type_spaces", "View", "{\"name\":\"x\" }  "),
        case("view.unknown_type", "View", r#"{"type":"fly"}"#),
        case(
            "view.wrong_type_in_flattened",
            "View",
            r#"{"type":"give","quantity":"2"}"#,
        ),
        case(
            "view.wrong_response",
            "View",
            r#"{"type":"kiss","response":"maybe"}"#,
        ),
        case(
            "view.duplicate_response",
            "View",
            r#"{"response":"accept","response":"refuse","type":"kiss"}"#,
        ),
        case(
            "view.duplicate_type",
            "View",
            r#"{"type":"kiss","type":"give"}"#,
        ),
        case(
            "view.unknown_field_out_of_range",
            "View",
            r#"{"type":"kiss","zz":1e400}"#,
        ),
        case(
            "view.unknown_field_kept",
            "View",
            r#"{"type":"kiss","zz":{"a":[1,2]}}"#,
        ),
        case("view.not_an_object", "View", "[1]"),
        case("view.syntax_error", "View", r#"{"type":"kiss",}"#),
        case(
            "holder.view_missing_type",
            "Holder",
            r#"{"view":{"name":"x"} ,"n":1}"#,
        ),
        case(
            "holder.view_wrong_type",
            "Holder",
            r#"{"view":{"type":"give","quantity":-1}}"#,
        ),
    ];
    // The recursion limit counts from the top of the body: `meta`'s value starts at depth 1.
    for (id, depth) in [("outer.meta_depth_126", 126), ("outer.meta_depth_127", 127)] {
        cases.push(case(
            id,
            "Outer",
            format!(
                "{{\"inner\":{{\"x\":1}},\"meta\":{}1{}}}",
                "[".repeat(depth),
                "]".repeat(depth)
            ),
        ));
    }
    // Bodies that are not UTF-8.
    cases.extend([
        Case {
            id: "plain.invalid_utf8_in_value",
            probe: "Plain",
            input: Input::Bytes(b"{\"name\":\"\xff\",\"count\":1,\"flag\":true}".to_vec()),
            content_type: Some("application/json"),
        },
        Case {
            id: "plain.invalid_utf8_in_skipped_value",
            probe: "Plain",
            input: Input::Bytes(
                b"{\"zz\":\"\xff\",\"name\":\"a\",\"count\":1,\"flag\":true}".to_vec(),
            ),
            content_type: Some("application/json"),
        },
        Case {
            id: "outer.invalid_utf8_in_nested_key",
            probe: "Outer",
            input: Input::Bytes(b"{\"inner\":{\"\xff\":1}}".to_vec()),
            content_type: Some("application/json"),
        },
    ]);
    // What axum refuses before reading the body.
    cases.extend([
        Case {
            id: "content_type.missing",
            probe: "Plain",
            input: Input::Text(r#"{"name":"a","count":1,"flag":true}"#.to_owned()),
            content_type: None,
        },
        Case {
            id: "content_type.text_plain",
            probe: "Plain",
            input: Input::Text(r#"{"name":"a","count":1,"flag":true}"#.to_owned()),
            content_type: Some("text/plain"),
        },
        Case {
            id: "content_type.charset",
            probe: "Plain",
            input: Input::Text(r#"{"name":"a","count":1,"flag":true}"#.to_owned()),
            content_type: Some("application/json; charset=utf-8"),
        },
        Case {
            id: "limit.exactly_2_mib",
            probe: "Plain",
            input: Input::Spaces(2_097_152),
            content_type: Some("application/json"),
        },
        Case {
            id: "limit.over_2_mib",
            probe: "Plain",
            input: Input::Spaces(2_097_153),
            content_type: Some("application/json"),
        },
    ]);
    cases
}

/// What `Json::from_bytes` runs, before it picks a rejection.
fn decode<T: DeserializeOwned + Debug>(bytes: &[u8]) -> Value {
    let mut deserializer = serde_json::Deserializer::from_slice(bytes);
    let error = |display: String, inner: &serde_json::Error| json!({ "err": {"display": display, "inner": inner.to_string(), "category": category(inner)}});
    match serde_path_to_error::deserialize::<_, T>(&mut deserializer) {
        // `end` runs outside the path tracking, so its error has no path.
        Ok(value) => match deserializer.end() {
            Ok(()) => json!({ "ok": format!("{value:?}") }),
            Err(e) => error(e.to_string(), &e),
        },
        Err(e) => error(e.to_string(), e.inner()),
    }
}

/// axum's answer to the request: null when it accepts the body, else `[status, body]`.
fn rejection<T: DeserializeOwned + Send>(
    runtime: &tokio::runtime::Runtime,
    body: Vec<u8>,
    content_type: Option<&str>,
) -> (Value, Value) {
    let mut request = Request::builder().method("POST").uri("/");
    if let Some(content_type) = content_type {
        request = request.header("content-type", content_type);
    }
    let request = request.body(Body::from(body)).expect("a request");
    runtime.block_on(async {
        match Json::<T>::from_request(request, &()).await {
            Ok(_) => (Value::Null, Value::Null),
            Err(rejection) => {
                let response = rejection.into_response();
                let status = response.status().as_u16();
                let bytes = response
                    .into_body()
                    .collect()
                    .await
                    .expect("a rejection body")
                    .to_bytes();
                let body = String::from_utf8(bytes.to_vec()).expect("a text body");
                (json!(status), json!(body))
            }
        }
    })
}

fn run_probe<T: DeserializeOwned + Debug + Send>(
    runtime: &tokio::runtime::Runtime,
    bytes: Vec<u8>,
    content_type: Option<&str>,
    parse: bool,
) -> (Value, Value, Value) {
    let result = if parse {
        decode::<T>(&bytes)
    } else {
        Value::Null
    };
    let (status, body) = rejection::<T>(runtime, bytes, content_type);
    (result, status, body)
}

pub fn golden() -> Result<String, String> {
    let runtime = tokio::runtime::Builder::new_current_thread()
        .build()
        .map_err(|e| e.to_string())?;
    let mut text = String::new();
    for case in cases() {
        let mut line = serde_json::Map::new();
        line.insert("id".to_owned(), json!(case.id));
        line.insert("probe".to_owned(), json!(case.probe));
        let bytes = match &case.input {
            Input::Text(t) => {
                line.insert("text".to_owned(), json!(t));
                t.as_bytes().to_vec()
            }
            Input::Bytes(b) => {
                line.insert("hex".to_owned(), json!(hex(b)));
                b.clone()
            }
            Input::Spaces(n) => {
                line.insert("spaces".to_owned(), json!(n));
                vec![b' '; *n]
            }
        };
        line.insert("content_type".to_owned(), json!(case.content_type));
        // axum reads the body only after the content type passes and within the limit.
        let parse = case.id != "content_type.missing"
            && case.id != "content_type.text_plain"
            && case.id != "limit.over_2_mib";
        let ct = case.content_type;
        let (result, status, body) = match case.probe {
            "Plain" => run_probe::<Plain>(&runtime, bytes, ct, parse),
            "Defaults" => run_probe::<Defaults>(&runtime, bytes, ct, parse),
            "StrictOne" => run_probe::<StrictOne>(&runtime, bytes, ct, parse),
            "StrictTwo" => run_probe::<StrictTwo>(&runtime, bytes, ct, parse),
            "StrictThree" => run_probe::<StrictThree>(&runtime, bytes, ct, parse),
            "Clothing" => run_probe::<Clothing>(&runtime, bytes, ct, parse),
            "Remain" => run_probe::<Remain>(&runtime, bytes, ct, parse),
            "Outer" => run_probe::<Outer>(&runtime, bytes, ct, parse),
            "Action" => run_probe::<Action>(&runtime, bytes, ct, parse),
            "View" => run_probe::<View>(&runtime, bytes, ct, parse),
            "Holder" => run_probe::<Holder>(&runtime, bytes, ct, parse),
            other => return Err(format!("{}: no probe {other}", case.id)),
        };
        line.insert("result".to_owned(), result);
        line.insert("status".to_owned(), status);
        line.insert("body".to_owned(), body);
        text.push_str(&Value::Object(line).to_string());
        text.push('\n');
    }
    Ok(text)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn case_ids_are_unique() {
        let mut ids: Vec<_> = cases().iter().map(|c| c.id).collect();
        ids.sort_unstable();
        let before = ids.len();
        ids.dedup();
        assert_eq!(ids.len(), before);
    }

    #[test]
    fn a_path_prefixes_the_message() {
        let result = decode::<Outer>(br#"{"inner":{"x":"1"}}"#);
        assert_eq!(
            result["err"]["display"],
            "inner.x: invalid type: string \"1\", expected u32 at line 1 column 17"
        );
    }
}
