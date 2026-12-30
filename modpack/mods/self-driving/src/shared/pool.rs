//! Independent CPU work on Windows' thread pool. No GTA memory on workers.
use alloc::vec::Vec;
use core::arch::asm;
use core::cell::UnsafeCell;
use core::ffi::c_void;
use core::mem::MaybeUninit;
use core::ptr::null_mut;
use core::sync::atomic::{AtomicUsize, Ordering::Relaxed};

/// Including the calling thread.
const LANES: usize = 4;

pub(super) mod ffi {
    use core::ffi::c_void;

    pub type Callback = unsafe extern "system" fn(instance: *mut c_void, context: *mut c_void, work: *mut c_void);

    #[link(name = "kernel32")]
    unsafe extern "system" {
        pub fn CreateThreadpoolWork(callback: Callback, context: *mut c_void, environment: *mut c_void) -> *mut c_void;
        pub fn SubmitThreadpoolWork(work: *mut c_void);
        pub fn WaitForThreadpoolWorkCallbacks(work: *mut c_void, cancel_pending: i32);
        pub fn CloseThreadpoolWork(work: *mut c_void);
        pub safe fn GetActiveProcessorCount(group: u16) -> u32;
    }
}

struct Job<'a, T, F> {
    visit: &'a F,
    slots: &'a [UnsafeCell<MaybeUninit<T>>],
    next: AtomicUsize,
    float_mode: u32,
}

impl<T: Send, F: Fn(usize) -> T + Sync> Job<'_, T, F> {
    /// Work is claimed dynamically, as items differ in cost, but each result goes to its own slot.
    fn drain(&self) {
        while let Some((i, slot)) = Some(self.next.fetch_add(1, Relaxed)).and_then(|i| Some((i, self.slots.get(i)?))) {
            let value = (self.visit)(i);
            // SAFETY: fetch_add hands out each slot once.
            unsafe { (*slot.get()).write(value) };
        }
    }

    unsafe extern "system" fn work(_: *mut c_void, context: *mut c_void, _: *mut c_void) {
        let job = unsafe { &*context.cast::<Self>() };
        // GTA may use other SSE rounding and denormal settings than the pool.
        let saved = float_mode();
        set_float_mode(job.float_mode);
        job.drain();
        set_float_mode(saved);
    }
}

fn float_mode() -> u32 {
    let mut mode = 0u32;
    unsafe { asm!("stmxcsr [{}]", in(reg) &mut mode, options(nostack)) };
    mode
}

fn set_float_mode(mode: u32) {
    unsafe { asm!("ldmxcsr [{}]", in(reg) &mode, options(nostack, readonly)) };
}

/// `visit(0..count)` in order, computed on several threads if there are at least `grain` items for each.
pub fn map<T: Send, F: Fn(usize) -> T + Sync>(count: usize, grain: usize, visit: F) -> Vec<T> {
    const ALL_GROUPS: u16 = 0xFFFF;
    let lanes = LANES.min(count / grain);
    let lanes = if lanes > 1 { lanes.min(ffi::GetActiveProcessorCount(ALL_GROUPS) as usize) } else { 1 };
    if lanes < 2 {
        return (0..count).map(visit).collect();
    }
    let slots: Vec<_> = (0..count).map(|_| UnsafeCell::new(MaybeUninit::uninit())).collect();
    let job = Job { visit: &visit, slots: &slots, next: AtomicUsize::new(0), float_mode: float_mode() };
    let context = (&raw const job).cast_mut().cast();
    // SAFETY: the pool is done with the job before this returns, and a panic ends the process.
    unsafe {
        let work = ffi::CreateThreadpoolWork(Job::<T, F>::work, context, null_mut());
        if work.is_null() {
            return (0..count).map(visit).collect();
        }
        for _ in 1..lanes {
            ffi::SubmitThreadpoolWork(work);
        }
        job.drain();
        // Everything has been claimed. Cancel callbacks still queued and join the rest.
        ffi::WaitForThreadpoolWorkCallbacks(work, 1);
        ffi::CloseThreadpoolWork(work);
        slots.into_iter().map(|slot| slot.into_inner().assume_init()).collect()
    }
}
