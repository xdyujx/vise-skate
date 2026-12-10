// vise-skate test bridge (2026-12-10): lets a local tool (tools/test/vise-test-bridge.ps1) drive the running game.
// OFF unless vise-skate.ini test_bridge=1. A worker thread serves \\.\pipe\vise-skate-test (local clients only), one
// JSON command per line, one JSON reply per line. Commands are queued and run in the plugin tick (natives only there);
// the worker returns the reply once the tick ran it (10 s timeout). `pad` / `pad_clear` are handled here; every other
// command goes to the handler plugin_entry passes to tick(). Commands: docs/test-bridge.md.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include "mini_json.hpp"

#include <string>

namespace testbridge {

// Reads ini test_bridge; starts the pipe worker when it is 1. Init thread, no natives.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

using Handler = std::string (*)(const mini_json::Value& cmd);  // returns one JSON object (no newline)

// Tick, before the pad is read: runs the queued commands.
void tick(Handler h);

// PadReader::read, before the packet count: merges the active `pad` override (tick thread only).
void apply_pad(SvPad& p);

// Milliseconds left on the pad override (0 = none).
int pad_ms_left();

// Plugin unload: stops and joins the worker (pending requests get an error reply).
void shutdown();

}  // namespace testbridge
