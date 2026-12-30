//! Metres, seconds, radians. Heading zero is north, positive left.
use core::arch::x86::{_mm_cvtsd_f64, _mm_cvtss_f32, _mm_set_sd, _mm_set_ss, _mm_sqrt_pd, _mm_sqrt_ss};
use core::ops::{Add, Mul, Neg, Sub};

pub use core::f32::consts::{PI, TAU};

// The C runtime's functions, not Rust's: LLVM may merge those into one that rounds differently, and even one bit in a
// heading can send a long simulated drive down a different path.
unsafe extern "C" {
    #[link_name = "sinf"]
    pub safe fn sin(x: f32) -> f32;
    #[link_name = "cosf"]
    pub safe fn cos(x: f32) -> f32;
    #[link_name = "tanf"]
    pub safe fn tan(x: f32) -> f32;
    #[link_name = "atanf"]
    pub safe fn atan(x: f32) -> f32;
    #[link_name = "atan2f"]
    pub safe fn atan2(y: f32, x: f32) -> f32;
    #[link_name = "acosf"]
    pub safe fn acos(x: f32) -> f32;
    #[link_name = "expf"]
    pub safe fn exp(x: f32) -> f32;
    #[link_name = "remainderf"]
    pub safe fn remainder(x: f32, y: f32) -> f32;
}

/// What Rust keeps in its standard library.
pub trait Float {
    fn sqrt(self) -> Self;
    fn ceil(self) -> Self;
    fn round(self) -> Self;
    fn floor(self) -> Self;
}

macro_rules! float {
    ($type:ty, $sqrt:expr, $ceil:ident, $round:ident, $floor:ident) => {
        impl Float for $type {
            fn sqrt(self) -> $type {
                // SAFETY: the mod requires SSE2.
                unsafe { $sqrt(self) }
            }
            fn ceil(self) -> $type {
                runtime::$ceil(self)
            }
            fn round(self) -> $type {
                runtime::$round(self)
            }
            fn floor(self) -> $type {
                runtime::$floor(self)
            }
        }
    };
}
float!(f32, |x| _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))), ceilf, roundf, floorf);
float!(f64, |x| _mm_cvtsd_f64(_mm_sqrt_pd(_mm_set_sd(x))), ceil, round, floor);

mod runtime {
    unsafe extern "C" {
        pub safe fn ceilf(x: f32) -> f32;
        pub safe fn roundf(x: f32) -> f32;
        pub safe fn floorf(x: f32) -> f32;
        pub safe fn ceil(x: f64) -> f64;
        pub safe fn round(x: f64) -> f64;
        pub safe fn floor(x: f64) -> f64;
    }
}

/// The same in double precision.
pub mod double {
    unsafe extern "C" {
        pub safe fn sin(x: f64) -> f64;
        pub safe fn cos(x: f64) -> f64;
        pub safe fn tan(x: f64) -> f64;
        pub safe fn asin(x: f64) -> f64;
        pub safe fn exp(x: f64) -> f64;
        pub safe fn remainder(x: f64, y: f64) -> f64;
    }

    pub fn lerp(a: f64, b: f64, t: f64) -> f64 {
        if t == 1.0 { b } else { a + t * (b - a) }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec2 {
    pub x: f32,
    pub y: f32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Vec3 {
    pub x: f32,
    pub y: f32,
    pub z: f32,
}

pub const fn vec2(x: f32, y: f32) -> Vec2 {
    Vec2 { x, y }
}

pub const fn vec3(x: f32, y: f32, z: f32) -> Vec3 {
    Vec3 { x, y, z }
}

impl Vec2 {
    pub const ZERO: Vec2 = vec2(0.0, 0.0);

    pub fn dot(self, o: Vec2) -> f32 {
        self.x * o.x + self.y * o.y
    }

    /// Rounded like `hypot`, which is several times slower here.
    pub fn length(self) -> f32 {
        let (x, y) = (f64::from(self.x), f64::from(self.y));
        (x * x + y * y).sqrt() as f32
    }

    /// In single precision, for geometry that was tuned with it.
    pub fn norm(self) -> f32 {
        self.dot(self).sqrt()
    }

    pub fn left(self) -> Vec2 {
        vec2(-self.y, self.x)
    }

    pub fn right(self) -> Vec2 {
        vec2(self.y, -self.x)
    }

    pub fn is_finite(self) -> bool {
        self.x.is_finite() && self.y.is_finite()
    }

    pub fn min(self, o: Vec2) -> Vec2 {
        vec2(self.x.min(o.x), self.y.min(o.y))
    }

    pub fn max(self, o: Vec2) -> Vec2 {
        vec2(self.x.max(o.x), self.y.max(o.y))
    }

    pub fn at_height(self, z: f32) -> Vec3 {
        vec3(self.x, self.y, z)
    }
}

impl Vec3 {
    pub fn xy(self) -> Vec2 {
        vec2(self.x, self.y)
    }

    pub fn dot(self, o: Vec3) -> f32 {
        self.x * o.x + self.y * o.y + self.z * o.z
    }

    pub fn cross(self, o: Vec3) -> Vec3 {
        vec3(self.y * o.z - self.z * o.y, self.z * o.x - self.x * o.z, self.x * o.y - self.y * o.x)
    }

    pub fn is_finite(self) -> bool {
        self.xy().is_finite() && self.z.is_finite()
    }

    pub fn min(self, o: Vec3) -> Vec3 {
        self.xy().min(o.xy()).at_height(self.z.min(o.z))
    }

    pub fn max(self, o: Vec3) -> Vec3 {
        self.xy().max(o.xy()).at_height(self.z.max(o.z))
    }
}

macro_rules! operators {
    ($type:ident, $($axis:ident),+) => {
        impl Add for $type {
            type Output = $type;
            fn add(self, o: $type) -> $type { $type { $($axis: self.$axis + o.$axis),+ } }
        }
        impl Sub for $type {
            type Output = $type;
            fn sub(self, o: $type) -> $type { $type { $($axis: self.$axis - o.$axis),+ } }
        }
        impl Mul<f32> for $type {
            type Output = $type;
            fn mul(self, s: f32) -> $type { $type { $($axis: self.$axis * s),+ } }
        }
        impl Neg for $type {
            type Output = $type;
            fn neg(self) -> $type { $type { $($axis: -self.$axis),+ } }
        }
    };
}
operators!(Vec2, x, y);
operators!(Vec3, x, y, z);

/// `a` at 0, `b` at 1.
pub trait Lerp: Copy {
    fn lerp(self, to: Self, f: f32) -> Self;
}

impl Lerp for f32 {
    fn lerp(self, to: f32, f: f32) -> f32 {
        self + f * (to - self)
    }
}

impl Lerp for Vec3 {
    fn lerp(self, to: Vec3, f: f32) -> Vec3 {
        vec3(self.x.lerp(to.x, f), self.y.lerp(to.y, f), self.z.lerp(to.z, f))
    }
}

pub fn wrap_angle(a: f32) -> f32 {
    if a.abs() <= 0.5 * TAU {
        return a;
    }
    let r = remainder(a, TAU);
    if r.is_finite() { r } else { 0.0 }
}

/// Between two headings, the short way round.
pub fn lerp_angle(a: f32, b: f32, f: f32) -> f32 {
    wrap_angle(a + f * wrap_angle(b - a))
}

pub fn heading_dir(heading: f32) -> Vec2 {
    vec2(-sin(heading), cos(heading))
}

pub fn dir_heading(d: Vec2) -> f32 {
    atan2(-d.x, d.y)
}

/// Rise per metre at a pitch given by its sine.
pub fn grade_of(pitch_sin: f32) -> f32 {
    pitch_sin / (1.0 - pitch_sin * pitch_sin).sqrt()
}

/// The first position of `t` in ascending `times`, with the fraction of the way from the entry before it. None if `t`
/// is outside.
pub fn bracket<T>(items: &[T], t: f32, time: impl Fn(&T) -> f32) -> Option<(&T, &T, f32)> {
    let i = items.partition_point(|item| time(item) < t);
    let (a, b) = (items.get(i.checked_sub(1)?)?, items.get(i)?);
    let span = time(b) - time(a);
    Some((a, b, if span > 0.0 { (t - time(a)) / span } else { 0.0 }))
}
