// SPDX-License-Identifier: MIT
//! The seeded sweeps: a pseudo-random sequence both sides can repeat, and the digest that stands
//! for a run of outputs. The C++ tests implement the same two functions.

/// splitmix64: the next value of the sequence that starts at `state`.
pub struct SplitMix64(pub u64);

impl SplitMix64 {
    pub fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }

    /// A value below `n` (`n` > 0), by remainder.
    pub fn below(&mut self, n: u64) -> u64 {
        self.next() % n
    }
}

/// 64-bit FNV-1a over the bytes fed to it.
pub struct Fnv1a(u64);

impl Fnv1a {
    pub fn new() -> Self {
        Fnv1a(0xCBF2_9CE4_8422_2325)
    }

    pub fn feed(&mut self, bytes: &[u8]) {
        for &b in bytes {
            self.0 ^= u64::from(b);
            self.0 = self.0.wrapping_mul(0x0000_0100_0000_01B3);
        }
    }

    /// The digest as 16 lower-case hex digits.
    pub fn hex(&self) -> String {
        format!("{:016x}", self.0)
    }
}

/// Lower-case hex of `bytes`.
pub fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn splitmix64_matches_its_reference_values() {
        // The first outputs for seed 0, as published with the algorithm.
        let mut rng = SplitMix64(0);
        assert_eq!(rng.next(), 0xE220_A839_7B1D_CDAF);
        assert_eq!(rng.next(), 0x6E78_9E6A_A1B9_65F4);
    }

    #[test]
    fn fnv1a_matches_its_reference_values() {
        let mut empty = Fnv1a::new();
        empty.feed(b"");
        assert_eq!(empty.hex(), "cbf29ce484222325");
        let mut a = Fnv1a::new();
        a.feed(b"a");
        assert_eq!(a.hex(), "af63dc4c8601ec8c");
    }

    #[test]
    fn hex_is_lower_case() {
        assert_eq!(hex(&[0, 0xff, 0x1a]), "00ff1a");
    }
}
