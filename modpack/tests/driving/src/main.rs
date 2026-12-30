//! Seeded worlds for the real planner. A trial has no shared mutable state, so its seed reproduces it completely.
//!
//!     lab --list                       ordinary cases (--list-all also includes survey-only worlds)
//!     lab --property NAME SEED COUNT    stops at the first failure
//!     lab --survey NAME SEED COUNT      reports every world
//!     lab [NAME]                        an ordinary run of every property with NAME in it
mod cases;
mod contact;
mod decision;
mod gauntlet;
mod generate;
mod host;
mod planner;
mod random;
mod samples;
mod sim;
mod world;
#[cfg(test)]
mod world_tests;

use cases::{CASES, Case};
use host::{Report, trial};
use std::process::ExitCode;
use std::sync::atomic::{AtomicUsize, Ordering::Relaxed};

fn print(case: &Case, seed: u32, report: &Report) {
    let inputs: Vec<_> = report.inputs.iter().map(|(key, value)| format!("\"{key}\":{value}")).collect();
    let (label, expected, actual) = report.mismatch.unwrap_or(("", 0, 0));
    println!(
        "{{\"case\":\"{}\",\"seed\":{seed},\"assertion\":\"{label}\",\"expected\":{expected},\"actual\":{actual},\"inputs\":{{{}}}}}",
        case.name,
        inputs.join(",")
    );
}

/// Every world's report, or with `stop` those up to the first failure: the same one on any number of threads.
fn run(case: &Case, seed: u32, count: usize, stop: bool) -> Vec<Report> {
    let first = AtomicUsize::new(count);
    let next = AtomicUsize::new(0);
    let worker = || {
        let mut reports = Vec::new();
        loop {
            let i = next.fetch_add(1, Relaxed);
            if i >= if stop { first.load(Relaxed) } else { count } {
                return reports;
            }
            let report = trial(|| (case.test)(seed + i as u32));
            if report.mismatch.is_some() {
                first.fetch_min(i, Relaxed);
            }
            reports.push((i, report));
        }
    };
    let threads = std::thread::available_parallelism().map_or(1, |n| n.get()).min(count);
    let mut reports: Vec<_> = std::thread::scope(|scope| {
        let workers: Vec<_> = (0..threads).map(|_| scope.spawn(worker)).collect();
        workers.into_iter().flat_map(|w| w.join().expect("driving trial panicked")).collect()
    });
    reports.sort_by_key(|&(i, _)| i);
    let end = if stop { first.into_inner().saturating_add(1) } else { count };
    reports.into_iter().take_while(|&(i, _)| i < end).map(|(_, report)| report).collect()
}

fn find(name: &str, seed: &str, count: &str) -> Option<(&'static Case, u32, u32)> {
    let case = CASES.iter().find(|case| case.name == name)?;
    let (seed, count): (u32, u32) = (seed.parse().ok()?, count.parse().ok()?);
    ((1..=10_000).contains(&count) && seed.checked_add(count - 1).is_some()).then_some((case, seed, count))
}

/// Whether all passed.
fn check(case: &Case, seed: u32, count: u32) -> bool {
    let reports = run(case, seed, count as usize, true);
    let failure = (seed..=u32::MAX).zip(&reports).find(|(_, report)| report.mismatch.is_some());
    if let Some((seed, report)) = failure {
        print(case, seed, report);
    }
    failure.is_none()
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let args: Vec<&str> = args.iter().map(String::as_str).collect();
    let done = |case: &Case, seed, count| {
        println!("{{\"case\":\"{}\",\"seed\":{seed},\"trials\":{count}}}", case.name);
        ExitCode::SUCCESS
    };
    match args[..] {
        [mode @ ("--list" | "--list-all")] => {
            for case in CASES.iter().filter(|case| case.seeds > 0 || mode == "--list-all") {
                println!("{}", case.name);
            }
            ExitCode::SUCCESS
        }
        [mode @ ("--property" | "--survey"), name, seed, count] => {
            let Some((case, seed, count)) = find(name, seed, count) else {
                eprintln!("No property {name:?}, or bad seeds");
                return ExitCode::from(2);
            };
            if mode == "--survey" {
                for (seed, report) in (seed..=u32::MAX).zip(run(case, seed, count as usize, false)) {
                    print(case, seed, &report);
                }
            } else if !check(case, seed, count) {
                return ExitCode::FAILURE;
            }
            done(case, seed, count)
        }
        [] | [_] => {
            let filter = args.first().copied().unwrap_or("");
            let mut cases = CASES.iter().filter(|case| case.seeds > 0 && case.name.contains(filter)).peekable();
            if cases.peek().is_none() {
                eprintln!("No property matches {filter:?}");
                return ExitCode::from(2);
            }
            for case in cases {
                println!("{}", case.name);
                if !check(case, 0, case.seeds) {
                    return ExitCode::FAILURE;
                }
            }
            ExitCode::SUCCESS
        }
        _ => {
            eprintln!(
                "usage: lab [--list | --list-all | NAME | --property NAME SEED COUNT | --survey NAME SEED COUNT]"
            );
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Workers finish in any order.
    #[test]
    fn the_first_failing_seed_is_reported() {
        let test = |seed: u32| {
            host::note("seed", seed as i32);
            std::thread::sleep(std::time::Duration::from_micros(u64::from(100 - seed)));
            host::check("small", seed < 7);
        };
        let case = Case { name: "example", seeds: 0, test };
        for _ in 0..20 {
            let reports = run(&case, 0, 100, true);
            assert!(reports.len() == 8 && reports[..7].iter().all(|r| r.mismatch.is_none()));
            assert_eq!(reports[7].mismatch, Some(("small", 1, 0)));
            assert_eq!(reports[7].inputs["seed"], 7);
        }
        assert_eq!(run(&case, 0, 100, false).len(), 100);
    }
}
