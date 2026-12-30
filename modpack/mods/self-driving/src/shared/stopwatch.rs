#[link(name = "kernel32")]
unsafe extern "system" {
    fn QueryPerformanceCounter(ticks: &mut i64) -> i32;
    fn QueryPerformanceFrequency(per_second: &mut i64) -> i32;
}

#[derive(Clone, Copy)]
pub struct Stopwatch {
    start: i64,
}

fn now() -> i64 {
    let mut ticks = 0;
    unsafe { QueryPerformanceCounter(&mut ticks) };
    ticks
}

impl Stopwatch {
    pub fn start() -> Stopwatch {
        Stopwatch { start: now() }
    }

    /// Microseconds.
    pub fn elapsed(&self) -> f32 {
        let mut frequency = 1;
        unsafe { QueryPerformanceFrequency(&mut frequency) };
        ((now() - self.start) as f64 * 1e6 / frequency as f64) as f32
    }
}
