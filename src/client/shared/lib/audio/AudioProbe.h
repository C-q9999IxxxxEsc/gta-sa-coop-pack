#pragma once

namespace coop::audio {

// Runs coop-server.exe --probe-audio once per process to make sure Windows' WinMM audio drivers
// do not crash inside the game process (see #80). Thread-safe and cached after the first check.
bool ProbeWinMM();

// Returns 0 if not checked yet, 1 if safe, -1 if the driver crashed during the probe.
int WinMMStatus();

}  // namespace coop::audio
