// The Rust side of radixbench.cone: the same six inputs (same xorshift, same value rules), the same two element
// types, 1,000,000 values, 9 timed rounds, median and spread in ms. It times radsort::sort_by_key (a stable radix
// sort, the reference for sortByIntKey) and the standard library's stable sort_by_key (driftsort). Build and run
// optimised, outside Congo, in a cargo project whose Cargo.toml has `radsort = "0.1"`:
//
//   cargo run --release
//
// (Not part of the Cone build; it is only the reference row of the table.)

use std::time::Instant;

#[derive(Clone)]
struct Rec {
    key: u64,
    id: u32,
    a: u64,
    b: u64,
}

fn next_rand(s: &mut u64) -> u64 {
    let mut x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    x
}

fn value(kind: i32, i: usize, s: &mut u64) -> u64 {
    let r = next_rand(s);
    match kind {
        0 => r & 255,
        1 => r & 65535,
        2 => r & 4294967295,
        3 => r,
        4 => i as u64,
        _ => r & 3,
    }
}

fn kind_name(kind: i32) -> &'static str {
    ["random 8 bits", "random 16 bits", "random 32 bits", "random 64 bits", "sorted 32 bits", "4 distinct"][kind as usize]
}

fn report(label: &str, way: &str, kind: i32, mut t: Vec<f64>, sum: u64) {
    t.sort_by(|a, b| a.partial_cmp(b).unwrap());
    println!("{} {}: {} median {:.2} ms ({:.0}-{:.0}), checksum {}", label, kind_name(kind), way, t[4], t[0], t[8], sum);
}

fn main() {
    let n = 1_000_000usize;
    for kind in 0..6 {
        let mut s = 12345u64;
        let src: Vec<u64> = (0..n).map(|i| value(kind, i, &mut s)).collect();
        let (mut tr, mut ts) = (Vec::new(), Vec::new());
        let (mut sr, mut ss) = (0u64, 0u64);
        for _ in 0..9 {
            let mut w = src.clone();
            let t0 = Instant::now();
            radsort::sort_by_key(&mut w, |x| *x);
            tr.push(t0.elapsed().as_secs_f64() * 1000.0);
            sr = w[0] + w[n / 2] * 3 + w[n - 1] * 7;
            let mut v = src.clone();
            let t1 = Instant::now();
            v.sort_by_key(|x| *x);
            ts.push(t1.elapsed().as_secs_f64() * 1000.0);
            ss = v[0] + v[n / 2] * 3 + v[n - 1] * 7;
        }
        report("u64", "radsort", kind, tr, sr);
        report("u64", "sort_by_key", kind, ts, ss);

        let mut s = 12345u64;
        let src: Vec<Rec> = (0..n).map(|i| Rec { key: value(kind, i, &mut s), id: i as u32, a: 2, b: 3 }).collect();
        let (mut tr, mut ts) = (Vec::new(), Vec::new());
        let (mut sr, mut ss) = (0u64, 0u64);
        for _ in 0..9 {
            let mut w = src.clone();
            let t0 = Instant::now();
            radsort::sort_by_key(&mut w, |x| x.key);
            tr.push(t0.elapsed().as_secs_f64() * 1000.0);
            sr = w[0].id as u64 + w[n / 2].id as u64 * 3 + w[n - 1].id as u64 * 7;
            let mut v = src.clone();
            let t1 = Instant::now();
            v.sort_by_key(|x| x.key);
            ts.push(t1.elapsed().as_secs_f64() * 1000.0);
            ss = v[0].id as u64 + v[n / 2].id as u64 * 3 + v[n - 1].id as u64 * 7;
        }
        report("32-byte struct", "radsort", kind, tr, sr);
        report("32-byte struct", "sort_by_key", kind, ts, ss);
        let _ = (src[0].a, src[0].b);
    }
}
