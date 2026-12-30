//! What Rust needs inside the game: the C runtime's memory, and an immediate stop on a bug.
use core::alloc::{GlobalAlloc, Layout};
use core::ffi::c_void;

unsafe extern "C" {
    fn malloc(size: usize) -> *mut c_void;
    fn realloc(block: *mut c_void, size: usize) -> *mut c_void;
    fn free(block: *mut c_void);
}

struct CRuntime;

/// Of every block from `malloc`. Nothing here needs more.
const ALIGNMENT: usize = 8;

unsafe impl GlobalAlloc for CRuntime {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        assert!(layout.align() <= ALIGNMENT);
        unsafe { malloc(layout.size()).cast() }
    }

    unsafe fn dealloc(&self, block: *mut u8, _: Layout) {
        unsafe { free(block.cast()) }
    }

    unsafe fn realloc(&self, block: *mut u8, _: Layout, size: usize) -> *mut u8 {
        unsafe { realloc(block.cast(), size).cast() }
    }
}

#[global_allocator]
static ALLOCATOR: CRuntime = CRuntime;

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { core::arch::asm!("ud2", options(noreturn)) }
}

/// `core` is built with unwind tables that name this symbol. Nothing unwinds with panic = "abort".
#[unsafe(no_mangle)]
extern "C" fn rust_eh_personality() {}
