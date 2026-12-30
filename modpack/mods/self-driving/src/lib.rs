//! The self-driving planner. Nothing here knows about GTA's memory: C++ copies the world out of the game, and drives
//! the car with the pedals and steering that come back.
#![no_std]

extern crate alloc;

pub mod app;
pub mod entities;
pub mod features;
pub mod shared;
pub mod widgets;
