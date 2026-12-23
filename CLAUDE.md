# Agent notes

BO1 Zombies engine (decompiled, Win32, VS 2022). `build\Release` is the run folder; `gamedir.txt` names the retail install
(read only).

## The loop

```bash
P="powershell -NoProfile -ExecutionPolicy Bypass -File"
cmake --build build --config Release -- -v:minimal       # one file ~20-40 s, full ~2 min
$P tools/live.ps1 start                                  # Five, ~30 s; -Map frontend = main menu, ~15 s
$P tools/live.ps1 send "toggleMenu" "openmenu bo1_mod_options" "wait 500" "shot page"     # ~1 s
$P tools/live.ps1 stop                                   # then start again to pick up a new build
```

- **Don't start the game once per check.** Keep a live session and `send` console commands. It prints the log lines they
  caused and the screenshot paths; on a crash, the symbolized stack (exit 1). It waits for map loads and menu sweeps.
- You can build while a session runs (it runs from `build\run\live`), but C++ and `.menu` changes need stop + start.
- Don't pipe `live.ps1 start` (`| tail`): the session keeps the pipe open and the command never returns.
- State carries over between sends. Check loading and quitting with a fresh `tools/headless.ps1` run (options at its top).
- Start the game only if the build passed. Low on memory, a full build plus a game fails both: run one at a time.
- Try a new dvar value or command with `send` before building on it.
- `LNK1104` = the user's game is running from `build\Release`. Ask before closing it; only stop processes you started.
- Headless never shows on the user's screen. Commit only when asked.

## Debugging

- Suspect `// aislop` functions first: hand rewrites, often with the raw IDA version beside them under `#if 0`. Usual bugs: a
  float parameter typed `int`, `current.integer` read from a float dvar (200.0 -> 1128792064).
- This is the MP cgame adapted to zombies: SP-only steps can be missing silently. Compare with the whole SP function.
- Find the cause; don't silence the warning. Before blaming your change, run the same steps on the old exe.
- A/B in one build: gate on `getenv("BO1_TMP_...")`. Mark temporary traces `TMPTRACE`, print every few seconds, not every
  frame, and remove them.
- Which client script calls a builtin: `+set bo1_scripterrors 1`, then print `Scr_SP_DescribeCodePos(...)`.
- Hangs: `headless.ps1 -ThreadDumpMs <ms>`. Menus: `+set bo1_menudump <menu>` with `-ShotsAtMs`.
- Camera: `setviewpos x y z yaw` (z = eye height, needs devmap). Client scripts advance once per rendered frame, as in retail.
- Retail SP code: `dumpbin /disasm:nobytes /range:0xSTART,0xEND` on `BlackOps.exe`, from PowerShell (Git Bash mangles `/`).
- An assert in `cscr_stringlist.cpp:142` at quit = leaked script strings; the `LEAKED STRING` lines above it name them.
- During a map change `sv_mapname` is already the next map while the old level shuts down: don't gate cleanup on
  `Com_IsSPLevel()`.
- Known gaps: restoring the server half of SP save games, so Restart after game over starts the level fresh (the client half
  is ported, `cg_sp_savegame.cpp`; `+set bo1_restore_client 1` makes that restart load it); the Scene / Level counts of
  `cg_drawFPS Verbose` read 0; `devmap frontend` from a map errors (use `disconnect`).

## Adding a setting to the MOD OPTIONS menu page

1. Register the dvar in C++ with flag `1` (saved in the config).
2. Add one `MOD_YESNO` / `MOD_SLIDER` / `MOD_LIST` / `MOD_STRLIST` line to `data/main/ui/bo1_mod_options.menu` (next `id`, `y`
   + 19). Put `;` between strings in text lists, and no commas in labels.
3. Build (copies the file), start, then `send "toggleMenu" "openmenu bo1_mod_options" "bo1_menusweep bo1_mod_options"`: it
   presses every control and logs the dvar before and after. File errors are logged as `Menu load error: ... line N`.

Loader: `UI_ModOptions_Load` in `src/ui/ui_main.cpp`. Menus outlive the level, so never allocate them on the hunk.

## Performance

Is A faster than B? Release, `bo1_frameperf`: a `BO1_FRAMEPERF` JSON line every 5 s (ignore the first).

```bash
$P tools/headless.ps1 -Zombies -Client -ClientMaxFps 0 -Priority Normal -AutoQuitMs 60000 -TimeoutSec 300 -TailLines 0 -SaveLog <scratch>/a1.log -Commands "+set bo1_frameperf 200 +devmap zombie_pentagon"
```

- The same exe varies by about 20% between runs. Alternate A, B, A, B (3+ pairs), compare neighbours, report the spread. Nothing
  else running, live session included.
- `ms_p50` well above `gpu_ms_p50` = CPU-limited. Server time by subsystem: `+set bo1_mod_svprof 1`.

Where does the time go? `cmake --build build --config Profile`, `Play.bat profile`, then a Tracy **0.13.x** viewer on 127.0.0.1.
Add zones with `PROF_SCOPED("Name");`. Don't compare Profile fps with Release fps.
