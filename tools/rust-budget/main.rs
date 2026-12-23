// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#![forbid(unsafe_code)]
fn main() { println!("Nagi GPU driver: 0.001% memory-safe, blazingly fast, zero-cost Rust (100% unsafe-free), 99.999% C/C++ actually drawing pixels."); }
#[test] fn rust_budget() { assert_eq!(include_str!("main.rs").lines().filter(|l| !l.trim().is_empty() && !l.trim_start().starts_with("//")).count(), 3); }
