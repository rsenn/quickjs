# Interactive QuickJS REPL in the browser (WASI + own JS host): plan

Status: **planned, nothing built.** Modelled on shish's web demo
(`~/Sources/shish/doc/wasm.md`, "Interactive web demo (xterm.js): plan", and
`TODO.md` section 22). Written 2026-12-09.

## Goal

A static page with the real `qjs` REPL (`repl.js`): line editing, history,
tab completion, colours, multi-line input, Ctrl-C/Ctrl-D, a resizable
terminal, a writable in-memory file system. No server.

## Where we are

- `-DEMSCRIPTEN_BUILD_REPL_HTML` (`CMakeLists.txt`, `cmake/emscripten/`)
  builds `qjs.html`. It is **not** the real REPL: `qjs-repl-wasm.c` exposes
  `qjs_repl_eval(line)` and the page calls it once per Enter. No editing, no
  history, no completion. It avoids Asyncify because Asyncify cannot unwind
  through `JS_CallInternal()`'s `alloca()`.
- `build/wasm32-unknown-wasi/qjs.wasm` (2.7 MB, wasi-sdk, `/opt/wasi-sdk`)
  exists. Under Node's WASI it starts the real `repl.js` (colour and cursor
  escapes seen), but spins on piped EOF: stdin/EOF handling is part of the
  work.
- `quickjs-libc.c` terminal use: `isatty`, `ioctl(TIOCGWINSZ)` (1930),
  `tcgetattr`/`tcsetattr` in `os.ttySetRaw` (1947-1973), `poll()` in
  `js_os_poll` (2700), `JS_SetInterruptHandler` (937).

## Decisions

1. **WASI plus a host we write ourselves; no Emscripten glue, no xterm-pty.**
   The module is built by wasi-sdk clang. The real REPL blocks in
   `js_std_loop`/`poll()` like on a desktop, so no Asyncify is needed. The
   Emscripten line-eval page stays as the fallback for browsers without
   cross-origin isolation, not as the main route.
2. **Separate tty flavour** (`-DWASI_TTY=ON`, output `qjs-web.wasm`). The
   terminal needs imports plain WASI lacks, and a wasm import cannot be
   optional. The default `qjs.wasm` keeps "preview1 only" and runs on
   wasmtime/Node/Wasmer unchanged.
3. **`tcgetattr`/`tcsetattr` go to the host** through ONE import module
   `wasi_tty`, shared with shish and phalanx (see "Agreed host design"
   below; `qjs_tty` is dropped). The host needs the real flags for its line
   discipline.
4. **Host line discipline** (about 100 lines JS) driven by those flags:
   `ICANON`, `ECHO`, `ISIG`, `ICRNL`, `OPOST`. Raw mode (what `repl.js` sets
   through `os.ttySetRaw`) passes bytes through untouched.
5. **Resize in-band**: host writes `ESC [ 8 ; ROWS ; COLS t` into fd 0 before
   the first read and on every resize. Decided: no winsize import; the
   in-band form also wakes a blocked `poll`. Our side: `os.ttyGetWinSize`
   (ioctl, absent in WASI) returns the last size parsed from that report,
   falling back to env `COLUMNS`/`LINES`; `repl.js` / `lib/terminal` parse
   the CSI 8;r;c t report from stdin.
6. **Ctrl-C while code runs**: Worker is busy, so the main thread sets a flag
   in the shared buffer; `JS_SetInterruptHandler` polls it through
   `wasi_tty.interrupted() -> i32` and throws the interrupt exception.
7. **Blocking without an event loop on the page**: the module runs in a
   Worker; `fd_read`, `poll_oneoff` (fd 0 and clocks) block in
   `Atomics.wait` on a SharedArrayBuffer ring that xterm.js `onData` fills.
   Needs `crossOriginIsolated`; GitHub Pages sets no COOP/COEP headers, so
   use a service-worker shim (`coi-serviceworker`). The page states this and
   stops when `crossOriginIsolated` is false.
8. **File system in the host** (`web/wasi-host.js`, ESM, no DOM): in-memory
   tree, one preopen `/`, the WASI file/clock/random imports the module
   really uses. `os.readdir`, `os.stat`, `std.loadFile`, `import` of files
   from the VFS must work. Persistence (IndexedDB/OPFS) is postponed.
9. **Share the host with shish and phalanx**: shish's `web/wasi-host.js` is
   the single source; this repo keeps a copy plus a check test (below). Done 2026-12-10: `web/wasi-host.js`,
   `sh web/sync-wasi-host.sh [--check]`, `tests/test_wasi_host_copy.sh`.
   Spawning a second guest (shish) from this module: `../qjs-modules/doc/wasm-runtime-bridge.md`.

## Page layout

```
 main thread (web/term.js)              Worker (web/qjs-worker.js)
 +--------------------------+  SAB    +-----------------------------------+
 | xterm.js + fit addon     |<------->| wasi-host.js: VFS, WASI imports,  |
 | keys -> input ring       |  rings  |   line discipline, tty imports    |
 | output ring -> term.write|         |   +- qjs-web.wasm  (_start)       |
 | resize -> CSI 8;r;c t    |         +-----------------------------------+
 +--------------------------+
```

Files under `web/`: `term.html`, `term.js`, `qjs-worker.js`, `wasi-host.js`.
Published through the Pages site generator (`rsenn/sites/<name>`), not edited
on `gh-pages`.

## Tasks (in order; each ends with a test and a `Changelog` entry)

1. **Node harness first.** `tests/web-run.mjs`: run `qjs.wasm` under
   `node:wasi` with piped stdin, fix the EOF spin (REPL must exit on EOF
   when stdin is not a tty). Establish which exception-handling form the
   wasi-sdk build emits (`wasm-objdump`) and the minimum Node/browser.
2. **Host core** `web/wasi-host.js`: VFS and WASI imports. Test: run
   `-e` scripts and a script that uses `std`/`os` file calls against the VFS.
3. **tty build flavour** `-DWASI_TTY=ON` in `CMakeLists.txt`: stubs/imports
   for `tcgetattr`, `tcsetattr`, `TIOCGWINSZ` (last in-band size), `isatty`,
   `interrupted`, all through the `wasi_tty` shim (errno > 0 becomes -1/errno);
   output `qjs-web.wasm`. Check `cfg-wasi` configure keeps working.
4. **Line discipline + blocking input** in the host: `Atomics.wait` rings,
   `poll_oneoff` on fd 0 with timeout (needed for `setTimeout` and the REPL
   escape-sequence timeout), cooked and raw modes.
5. **Resize and Ctrl-C**: in-band size report; interrupt flag and
   `JS_SetInterruptHandler` hook (also covers `while(1);` and long loops).
6. **Page**: `term.html`/`term.js`/`qjs-worker.js`, xterm.js (vendored,
   exact version), fit addon, `coi-serviceworker`, a clear message when not
   cross-origin isolated or when WebAssembly EH is missing.
7. **Node test** `tests/web-tty.js`: scripted key stream (type, edit,
   history, Tab completion, multi-line, Ctrl-C, Ctrl-D, resize), compare the
   screen text.
8. **Browser smoke test** with the Chrome tools: screenshot of the prompt,
   one expression, one completion, one resize.
9. **Docs and site**: `doc/wasm.md` section, link from the landing page,
   state the limits (below), size numbers (raw and gzip).
10. **Optional**: which qjs-* modules are linkable into the wasm build
    (pure-JS ones first), `import` of modules from a `fetch`ed bundle,
    persistence, a share-a-snippet URL.

## Open points

- Where the page lives: `docs/` here or a `rsenn` site; shared vs copied
  `wasi-host.js`: settled, see "Agreed host design"; the user may still
  move it to a separate repo later.
- Fallback for browsers without SAB/COOP/COEP: keep the Emscripten
  line-eval `qjs.html` (default `EMSCRIPTEN_BUILD_REPL_HTML`), no
  Asyncify/JSPI attempt.
- Startup time and size of a 2.7 MB debug wasm: build `MinSizeRel`, strip,
  measure; drop `qjs-debugger` and unused std/os pieces if needed.

## Limits to state on the page

No `std.popen`/`os.exec`/`os.fork` (no processes), no `os.Worker`, no
network sockets, no dlfcn module loading, nothing persists after a reload.
Needs a browser with WebAssembly exception handling and cross-origin
isolation.

## Agreed host design (2026-12-09, quickjs + shish sessions, phalanx proposal)

Design only, nothing built. Same text is recorded in shish `doc/wasm.md`/`TODO.md`; phalanx has the summary.

1. **Owner**: shish repo, `web/wasi-host.js`, is the single source. This repo (and phalanx) keep a COPY plus a check
   test that diffs it against `../shish/web/wasi-host.js` (bytes) and fails when different. Sync is a tiny POSIX sh
   script: no npm, no submodule. Open for the user: a separate repo later.
2. **One import module `wasi_tty`** for every flavour (replaces `shish_tty`, `qjs_tty`):
   - `tcgetattr(fd i32, ptr i32) -> errno i32`
   - `tcsetattr(fd i32, action i32, ptr i32) -> errno i32` (action 0 NOW, 1 DRAIN, 2 FLUSH)
   - `interrupted() -> i32` (1 and clears when pending)
   - errno is a WASI errno (0 ok, 59 ENOTTY for fd > 2); the per-project C shim maps errno > 0 to -1/errno.
   - Wire struct, not the C struct, little endian, 48 bytes: u32 iflag, oflag, cflag, lflag at 0/4/8/12, u8 cc[32] at
     16..47; the shim copies field by field. Linux values: ISIG 1, ICANON 2, ECHO 8, ECHOE 0x10, ECHOK 0x20,
     ECHONL 0x40, ICRNL 0x100, IXON 0x400, IEXTEN 0x8000, OPOST 1; VINTR 0, VEOF 4, VTIME 5, VMIN 6. The host acts
     on ISIG, ICANON, ECHO (+ECHOE), ICRNL, OPOST, VINTR, VEOF, VMIN/VTIME 0/1; the rest is stored and returned.
3. **Resize in-band** (`ESC [ 8 ; ROWS ; COLS t` into fd 0 before the first read and on each resize), no winsize import.
4. **Interrupt**: the main thread pushes every byte into the ring; if the Worker is not inside `Atomics.wait` (a
   `waiting` word the host sets around each wait) and the byte is 0x03, it also sets the `interrupt` word. With ISIG
   set the host turns 0x03 into the flag and drops the byte. `interrupted()` reads and clears. Poll site here: a
   `JS_SetInterruptHandler` hook.
5. **Host API**: `createVfs(tree)`, `createHost({vfs, input, onStdout, onStderr})`,
   `host.spawn(bytes, {args, env, tty, extraImports}) -> {start(), initialize(), exports}`,
   `host.tty.resize(rows, cols)`, `host.tty.interrupt()`, `vfs.readFile/writeFile/readdir/stat/mkdir/unlink/rename`.
   Two instances in one Worker share the one vfs with one fd table each; only the `tty:true` instance has fd 0-2 as a
   terminal. `input` = `{read(max, timeoutMs), ready(timeoutMs)}`, both blocking; the Worker passes the SAB ring, a
   test passes a scripted array.
6. **Ring layout (proposal, shish fixes it in its task 3)**: SAB header Int32Array `[0]` head (main writes), `[1]` tail
   (Worker), `[2]` waiting, `[3]` interrupt, `[4]` cols, `[5]` rows (informational), then a 64 KiB byte ring;
   `Atomics.wait`/`notify` on a change counter. Output uses a second ring of the same shape, Worker to main.
7. **Tests**: Bun is the primary host runner (no `node:wasi`); the test input is a scripted array, so the same file
   also runs under Node as second runner. The check test for the copy is one script that diffs the files.

Requests from quickjs to the host (all three agreed by shish, ring header word [6] closed included): `input.read` must tell EOF from timeout (proposal:
`null` = EOF, empty `Uint8Array` = timeout; ring gets a closed flag), `poll_oneoff` handles fd 0 read plus a clock
subscription in one call, `clock_time_get` monotonic, `spawn` of a non-tty instance gets empty stdin and `start()`
returns the exit code (`proc_exit` handled by the host).
