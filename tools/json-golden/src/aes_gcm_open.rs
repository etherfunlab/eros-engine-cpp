// SPDX-License-Identifier: MIT
//! `aes.gcm`: aes-gcm 0.10.3's `Aes256Gcm` as upstream's `byoc.rs` uses it, a 12-byte nonce, a
//! 16-byte tag at the end of the ciphertext and no associated data.
//!
//! Each line is `{"case", "key", "nonce", "sealed", "opened"}`, the bytes in hex: `opened` is what
//! `new_from_slice(key)` and `decrypt(nonce, sealed)` give, or null where either refuses. The
//! first lines hold what `encrypt` made of plaintexts of lengths around the block size; the rest
//! are one of those changed in every byte, cut, extended, or opened under another key or nonce.

use aes_gcm::aead::Aead;
use aes_gcm::{Aes256Gcm, KeyInit, Nonce};
use serde_json::json;

use crate::digest::{SplitMix64, hex};

const LENGTHS: [usize; 16] = [
    0, 1, 2, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 1000,
];

fn bytes(rng: &mut SplitMix64, count: usize) -> Vec<u8> {
    (0..count).map(|_| rng.below(256) as u8).collect()
}

fn open(key: &[u8], nonce: &[u8; 12], sealed: &[u8]) -> Option<Vec<u8>> {
    let cipher = Aes256Gcm::new_from_slice(key).ok()?;
    cipher.decrypt(&Nonce::from(*nonce), sealed).ok()
}

pub fn golden() -> Result<String, String> {
    let mut text = String::new();
    let mut add = |case: &str, key: &[u8], nonce: &[u8; 12], sealed: &[u8]| {
        let line = json!({
            "case": case,
            "key": hex(key),
            "nonce": hex(nonce),
            "sealed": hex(sealed),
            "opened": open(key, nonce, sealed).map(|plaintext| hex(&plaintext)),
        });
        text.push_str(&line.to_string());
        text.push('\n');
    };

    let mut rng = SplitMix64(0);
    let seal = |key: &[u8], nonce: &[u8; 12], plaintext: &[u8]| -> Result<Vec<u8>, String> {
        Aes256Gcm::new_from_slice(key)
            .map_err(|e| e.to_string())?
            .encrypt(&Nonce::from(*nonce), plaintext)
            .map_err(|e| e.to_string())
    };
    let nonce_of = |rng: &mut SplitMix64| -> [u8; 12] {
        let mut nonce = [0; 12];
        nonce.copy_from_slice(&bytes(rng, 12));
        nonce
    };

    // All zeros, then drawn keys, nonces and plaintexts.
    add(
        "sealed",
        &[0; 32],
        &[0; 12],
        &seal(&[0; 32], &[0; 12], &[0; 16])?,
    );
    for length in LENGTHS {
        let key = bytes(&mut rng, 32);
        let nonce = nonce_of(&mut rng);
        let plaintext = bytes(&mut rng, length);
        add("sealed", &key, &nonce, &seal(&key, &nonce, &plaintext)?);
    }

    let key = bytes(&mut rng, 32);
    let nonce = nonce_of(&mut rng);
    let sealed = seal(&key, &nonce, &bytes(&mut rng, 20))?;
    for at in 0..sealed.len() {
        let mut changed = sealed.clone();
        changed[at] ^= 1 << (at % 8);
        add("changed", &key, &nonce, &changed);
    }
    for length in 0..sealed.len() {
        add("cut", &key, &nonce, &sealed[..length]);
    }
    add(
        "extended",
        &key,
        &nonce,
        &[sealed.as_slice(), &[0]].concat(),
    );
    let mut other_key = key.clone();
    other_key[31] ^= 1;
    add("another key", &other_key, &nonce, &sealed);
    let mut other_nonce = nonce;
    other_nonce[0] ^= 0x80;
    add("another nonce", &key, &other_nonce, &sealed);
    for length in [0, 16, 24, 31] {
        add("a key of another length", &key[..length], &nonce, &sealed);
    }
    let long_key = [key.as_slice(), &[0]].concat();
    add("a key of another length", &long_key, &nonce, &sealed);
    Ok(text)
}
