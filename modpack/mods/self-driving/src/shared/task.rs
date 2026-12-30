//! One long computation in the background, on Windows' thread pool.
use super::pool::ffi;
use alloc::boxed::Box;
use core::cell::UnsafeCell;
use core::ffi::c_void;
use core::sync::atomic::{AtomicBool, Ordering};

type Run<T> = Box<dyn FnOnce(&AtomicBool) -> T + Send>;

struct Shared<T> {
    run: UnsafeCell<Option<Run<T>>>,
    result: UnsafeCell<Option<T>>,
    done: AtomicBool,
    cancel: AtomicBool,
}

pub struct Task<T: Send> {
    shared: Box<Shared<T>>,
    work: *mut c_void,
}

unsafe extern "system" fn work<T: Send>(_: *mut c_void, context: *mut c_void, _: *mut c_void) {
    // SAFETY: the task waits for this in `drop`, and leaves the cells alone until `done`.
    unsafe {
        let shared = &*context.cast::<Shared<T>>();
        if let Some(run) = (*shared.run.get()).take() {
            *shared.result.get() = Some(run(&shared.cancel));
        }
        shared.done.store(true, Ordering::Release);
    }
}

impl<T: Send> Task<T> {
    /// `run` should look at its flag now and then, and stop once it is set. None if Windows has no room for it.
    pub fn spawn(run: impl FnOnce(&AtomicBool) -> T + Send + 'static) -> Option<Task<T>> {
        let shared = Box::new(Shared {
            run: UnsafeCell::new(Some(Box::new(run))),
            result: UnsafeCell::new(None),
            done: AtomicBool::new(false),
            cancel: AtomicBool::new(false),
        });
        let context = (&raw const *shared).cast_mut().cast();
        let work = unsafe { ffi::CreateThreadpoolWork(work::<T>, context, core::ptr::null_mut()) };
        if work.is_null() {
            return None;
        }
        unsafe { ffi::SubmitThreadpoolWork(work) };
        Some(Task { shared, work })
    }

    /// Once, when it is done.
    pub fn result(&mut self) -> Option<T> {
        if !self.shared.done.load(Ordering::Acquire) {
            return None;
        }
        self.shared.result.get_mut().take()
    }
}

impl<T: Send> Drop for Task<T> {
    fn drop(&mut self) {
        self.shared.cancel.store(true, Ordering::Relaxed);
        unsafe {
            ffi::WaitForThreadpoolWorkCallbacks(self.work, 1);
            ffi::CloseThreadpoolWork(self.work);
        }
    }
}
