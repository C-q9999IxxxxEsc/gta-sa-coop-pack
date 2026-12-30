//! Replays recorded rides with the mod's planner and car model. The Python tools send recordings as packets (see
//! ride_packet.py) and read the results.
mod bench;
mod clock;
mod config;
mod contact;
mod packet;
mod paths;
mod physics;
mod predict;
mod simulate;
mod traffic;
mod trajectories;

use packet::{Reader, Writer};
use std::io::{self, BufRead, Read, Write};
use std::process::ExitCode;

/// A bad packet.
pub type Result<T> = std::result::Result<T, String>;

/// Answers one packet after another until the input ends.
fn serve(answer: fn(&mut Reader) -> Result<Writer>) -> Result<()> {
    let (mut input, mut output) = (io::stdin().lock(), io::stdout().lock());
    // EOF is clean only between packets, not partway through a length prefix.
    while !input.fill_buf().map_err(|e| e.to_string())?.is_empty() {
        let mut size = [0; 4];
        input.read_exact(&mut size).map_err(|_| "short packet header")?;
        let size = u32::from_le_bytes(size) as usize;
        if size == 0 || size > 512 << 20 {
            return Err("bad packet size".into());
        }
        let mut data = vec![0; size];
        input.read_exact(&mut data).map_err(|_| "short packet")?;
        let mut reader = Reader::new(&data);
        let out = answer(&mut reader)?;
        reader.finish()?;
        output.write_all(out.bytes()).and_then(|()| output.flush()).map_err(|e| e.to_string())?;
    }
    Ok(())
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let args: Vec<&str> = args.iter().map(String::as_str).collect();
    let result = match args[..] {
        ["simulate"] => serve(simulate::answer),
        ["trajectories"] => serve(trajectories::answer),
        ["predict"] => serve(predict::answer),
        ["paths"] => serve(paths::answer),
        ["physics"] => physics::run(None),
        ["physics", mode] => physics::run(Some(mode)),
        ["bench"] => bench::run(),
        _ => Err("usage: rides simulate | trajectories | predict | paths | physics [MODE] | bench".into()),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("rides: {message}");
            ExitCode::FAILURE
        }
    }
}
