//! What a trial reports, and the C runtime's math. The inputs are small integers for the failure message; the seed, not
//! this partial list, is the reproducer.

use std::cell::RefCell;
use std::collections::BTreeMap;

// Use the very same functions as the planner: even a one-ulp change in a segment heading can send a long
// closed-loop drive down a different path.
unsafe extern "C" {
    #[link_name = "sinf"]
    pub safe fn sin(x: f32) -> f32;
    #[link_name = "cosf"]
    pub safe fn cos(x: f32) -> f32;
    #[link_name = "atan2f"]
    pub safe fn angle(y: f32, x: f32) -> f32;
    #[link_name = "hypotf"]
    pub safe fn length(x: f32, y: f32) -> f32;
    #[link_name = "sin"]
    pub safe fn sin64(x: f64) -> f64;
    #[link_name = "cos"]
    pub safe fn cos64(x: f64) -> f64;
    #[link_name = "atan2"]
    pub safe fn angle64(y: f64, x: f64) -> f64;
    #[link_name = "floorf"]
    pub safe fn floor(x: f32) -> f32;
    #[link_name = "floor"]
    pub safe fn floor64(x: f64) -> f64;
}

/// What one trial noted, and its first mismatch: label, expected, actual.
#[derive(Clone, Debug, Default)]
pub struct Report {
    pub inputs: BTreeMap<&'static str, i32>,
    pub mismatch: Option<(&'static str, i32, i32)>,
}

thread_local! {
    static REPORT: RefCell<Report> = RefCell::default();
}

pub fn trial(test: impl FnOnce()) -> Report {
    REPORT.take();
    test();
    REPORT.take()
}

/// The values at the first mismatch, or the last ones.
pub fn note(key: &'static str, value: i32) {
    REPORT.with_borrow_mut(|report| {
        if report.mismatch.is_none() {
            report.inputs.insert(key, value);
        }
    });
}

/// Only the first mismatch of a trial counts.
pub fn mismatch(label: &'static str, expected: i32, actual: i32) {
    REPORT.with_borrow_mut(|report| {
        report.mismatch.get_or_insert((label, expected, actual));
    });
}

pub fn input(key: &'static str, value: i32) -> i32 {
    note(key, value);
    value
}

pub fn check(label: &'static str, ok: bool) {
    if !ok {
        mismatch(label, 1, 0);
    }
}
