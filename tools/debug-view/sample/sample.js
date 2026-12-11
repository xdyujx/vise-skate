// Synthetic log snippet for ?selftest (made-up names and numbers in the real line formats; no game data).
// Loaded by index.html (file:// can't fetch) and by `node tools/debug-view/app.js --selftest`.
var SAMPLE = {
  vise: [
    '[INFO] vise_core bootstrap started',
    '[INFO] [skate] runtime C:\\x\\SkateVRuntime.dll loaded: ABI 8; optional exports: sv_set_host_world yes',
    '[INFO] [skate] host world push 1 (sample) [AUTO COLLISION OFF]: sv_set_host_world(1000 triangles = 10 heightfield g2 (0 covered by fine cells left out) + 20 fine + 900 baked (0 live triangles under baked cells left out) + 0 walls + 70 rails + 0 marker tile + 0 patch) -> 1',
    '[INFO] [skate] lean (5 s): 300 ticks (game frames since the last tick: 0 in 0, 2+ in 30); pose tick 400 us avg / 9000 max; garment ticks 3 us avg / 35 max',
    '[INFO] [skate] rails: 1 s: 5 of 100 rails in range (map rails 50, 0 capped) -> 4 emitted (40 tris) | verify: 0 probes',
    '[INFO] [skate] perf: 1 s (riding): game frame avg 16.7 ms (60 fps), max 40.0 ms (GET_FRAME_TIME, 60 ticks); tick interval avg 16.9 ms (59 fps), max 45.5 ms | our tick avg 900 us, max 3000 us (5.4 % of the frame) | avg/max us per tick: step 100/200',
    '[INFO] [skate] host world push 2 (fine) [AUTO COLLISION OFF]: sv_set_host_world(1200 triangles = 10 heightfield g2 (0 covered by fine cells left out) + 220 fine + 900 baked (0 live triangles under baked cells left out) + 0 walls + 70 rails + 0 marker tile + 0 patch) -> 1',
    '[INFO] [skate] wcache: [1 s] tiles 4 loaded (2 pending, 0 absent, 0 bad), 3 pushed = 900 triangles (0 tiles over wcache_max_tris)',
    '[INFO] [skate] dynamic: mover #7 prop_test_bridge STARTS MOVING at (1.00, 2.00, 3.00): moved 0.000 m; hinge bone 3 at 13.16 deg, tip bone 4 drift 0.00 m',
    '[INFO] [skate] dynamic: mover #7 prop_test_bridge moving at (1.00, 2.00, 3.00): moved 0.100 m; hinge bone 3 at 40.50 deg, tip bone 4 drift 0.10 m',
    '[INFO] [skate] dynamic: fragment prop_test_cone #9 at (1.0, 2.0, 3.0): 0 of 4 parts broken (own bound) -> collision from the model\'s shape',
    '[INFO] [skate] dynamic: 1 s: 10 list reads (game listed 3 vehicles, 5 peds), 8 tracked | sent 10 times, avg 6.0 bodies (2.0 vehicles, 4.0 peds), max 7',
    '[WARN] [skate] safeguard: fell through at (1.0, 2.0, 3.0) state \'BipedAir\' -> respawn at (4.0, 5.0, 6.5) heading 90.0 deg (#1)',
    '[INFO] [skate] host world push 3 (deferred) [AUTO COLLISION OFF]: sv_set_host_world(1300 triangles = 10 heightfield g2 (0 covered by fine cells left out) + 320 fine + 900 baked (0 live triangles under baked cells left out) + 0 walls + 70 rails + 0 marker tile + 0 patch) -> 1',
    '[INFO] [skate] dynamic: mover #7 prop_test_bridge STOPPED at (1.00, 2.00, 3.00): moved 0.200 m; hinge bone 3 at 80.00 deg, tip bone 4 drift 0.20 m',
  ].join('\n') + '\n',
  runtime: [
    '[    0.000] SkateVRuntime ABI 8, Skate source old',
    '[    5.000] host world: generation 1, 1000 triangles around (1, 2, 3)',
    '[    6.000] perf 2.0s: 63 ticks (31.4/s, period 16.67ms) tick avg 0.75ms max 1.57ms, publish max 0.71ms, 74 batches max 2 frames, install max 0.0ms',
    '[    0.000] SkateVRuntime ABI 8, Skate source new',
    '[   10.000] host world: generation 1, 1000 triangles around (1, 2, 3)',
    '[   10.500] collision source around (1, 2): host world generation 1: 1000 of 1000 triangles (sampled around (1, 2)); built 12 ms',
    '[   11.000] collision streamed around (1, 2): 1000 triangles, 42 rails, 51ms after the request',
    '[   12.000] live static bounds: area around (1, 2): 40 pieces (1 failed, 0 stale), 5000 live triangles + 300 host (non-tile) + 200 tile triangles kept (100 dropped, 0 cells tiles-only, 0 cells with tile fallback); walk 7 ms, built 250 ms',
    '[   13.000] perf 2.0s: 120 ticks (60.0/s, period 16.67ms) tick avg 0.80ms max 4.50ms, publish max 0.70ms, 74 batches max 2 frames, install max 1.5ms',
    '[   20.000] host world: generation 2, 1200 triangles around (1, 2, 3)',
    '[   21.000] live static bounds: rebuild asked: host set changed (non-tile)',
    '[   22.000] bail tick=300 pos=(1.00, 2.00, 3.00) speed 2.10 -> 2.09 from=BipedAir to=WipeoutGround',
    '[   30.000] host world: generation 3, 1300 triangles around (1, 2, 3)',
    '[   31.000] lifecycle Riding -> Released (off the board)',
  ].join('\n') + '\n',
  // skate-stats.jsonl in the plugin's format (src/stats.cpp to_json): before the runtime is up, riding, on foot
  stats: [
    '{"t":1.00,"riding":0,"ticks":60,"skip":0,"dup":0,"frame_avg":16.60,"frame_max":17.00,"gap_avg":16.70,"gap_max":18.00,"tick_avg_us":200,"tick_max_us":500,"stats_us":0.5,"push":{"sent":0,"same":0,"deferred":0,"gen":0,"why":"","tris":0,"hf":0,"fine":0,"baked":0,"walls":0,"rails":0}}',
    '{"t":8.00,"riding":1,"ticks":60,"skip":3,"dup":0,"frame_avg":16.60,"frame_max":40.00,"gap_avg":16.70,"gap_max":45.50,"tick_avg_us":900,"tick_max_us":3000,"stats_us":1.2,"push":{"sent":1,"same":2,"deferred":0,"gen":2,"why":"fine","tris":1200,"hf":10,"fine":220,"baked":900,"walls":0,"rails":70},"sk":{"rt":12.500,"steps":120,"step_avg":0.80,"step_max":4.50,"installs":1,"install_max":1.50,"builds":1,"build_ms":250,"walk_ms":7,"area_tris":5500,"stream_tris":5400,"stream_rails":1612,"pieces":40,"failed":1,"stale":0,"live_tris":5000,"host_tris":300,"tile_tris":200,"gen":2,"world_tris":1200},"rails":{"in_range":5,"total":100,"emitted":4,"tris":40},"dyn":{"scans":10,"veh":3,"peds":5,"tracked":8,"bodies":6.0,"props":2.0,"listed":12,"oscans":1,"ofail":0,"mreads":7,"mlost":0,"us_avg":40,"us_max":300}}',
    '{"t":9.00,"riding":0,"ticks":60,"skip":0,"dup":0,"frame_avg":16.60,"frame_max":17.00,"gap_avg":16.70,"gap_max":18.00,"tick_avg_us":200,"tick_max_us":500,"stats_us":1.0,"push":{"sent":0,"same":0,"deferred":0,"gen":2,"why":"","tris":0,"hf":0,"fine":0,"baked":0,"walls":0,"rails":0},"sk":{"rt":13.500,"steps":120,"step_avg":0.80,"step_max":1.00,"installs":0,"install_max":0.00,"builds":0,"build_ms":250,"walk_ms":7,"area_tris":5500,"stream_tris":5400,"stream_rails":1612,"pieces":40,"failed":1,"stale":0,"live_tris":5000,"host_tris":300,"tile_tris":200,"gen":2,"world_tris":1200}}',
  ].join('\n') + '\n',
  // expected event counts in the newest session view, plus alignment checks (see selftest() in app.js)
  expect: { rtSessions: 2, viseLoads: 1, gen: 3, push: 3, lean: 1, perf: 1, rtperf: 1, rails1s: 1, wcache: 1, mover: 3,
            fragment: 1, dyn1s: 1, safeguard: 1, csrc: 1, stream: 1, lsb: 1, lsbask: 1, bail: 1, lifecycle: 1 },
};
if (typeof module !== 'undefined') module.exports = SAMPLE;
