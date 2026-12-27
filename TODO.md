# TODO

(The older free-form list is in `TODO`.)

## Debugger: remaining DAP feature gaps

Groups 1-4 are done on both sides and documented in `doc/debugger.texi` (engine patches
`patches/010`-`015`; adapter in `~/Sources/qjs-debugger`). Split of work: **E** = engine side
(this repo: `quickjs-debugger.c/.h`, `quickjs.c`, new patch in `patches/`), **A** = adapter side
(qjs-debugger repo; ask the `qjs-debugger` session). Every item needs a test, a section in
`doc/debugger.texi` and a README line. Engine part first, then adapter, one patch per group. Never
advertise a capability the adapter does not handle.

Rules: engine messages are additive and old adapters keep working; no new unsolicited events by
default (the SIGUSR1 attach must keep working); evaluation in a stop check must not re-enter the
debugger.

### Open from groups 1-3

- [~] **goto / gotoTargets** (item 11, E+A). Postponed: the interpreter keeps the pc in a local and the
  stack depth at a target pc is not known at run time. Needs a per-function compile-time table of stack
  depths kept after compilation. `goto` = set the frame's pc to a line in the same frame when depths match.
- [ ] Keep source of eval'd code (names starting with `<`) so `source` works for it (E).
- [ ] Unverified: a second JSContext (multi-entry `threads`, thread events), restart with stopOnEntry,
  the `breakpointLocations` empty-answer fallback, real VS Code, `--pid` attach to a target without
  `QUICKJS_DEBUG_KEEP_SOURCE` through the adapter, non-Linux: `quickjs-debugger-transport-win.c` has no
  signal support and the port-0/stderr print only touch the unix transport.
- [ ] Decide before 17/18 whether the engine protocol gets a version/capabilities handshake
  (`{"type":"capabilities"}`) so a new adapter can detect an old engine.
- Dropped: `restartFrame` (needs unwinding the C stack of nested `JS_CallInternal`).

### Open: not started

- [ ] Data breakpoints on frame locals (needs a different snapshot source than an object property).
- [ ] Unverified: instruction stepping (adapter done, uncommitted in qjs-debugger): real VS Code disassembly
  view, the self-jump edge (`while(1);`), no specific tests for the hitCondition and multi-byte `bytes` fixes.
- [ ] Unverified (adapter side of group 4 is done, uncommitted in qjs-debugger): real VS Code (hex editor,
  disassembly view); data breakpoints with condition/hitCondition and instruction breakpoints with
  condition/hitCondition (pass-through only); a disassemble reference that outlived a resume (stale frame
  index); one non-reproducible `dap-features` failure in a full `test/run.sh` run (suspected port collision of
  adapter processes, `20000+pid%40000`); the installed qjsm links an older libquickjs.so, tests need
  `LD_LIBRARY_PATH=~/Sources/quickjs/build/x86_64-linux-gnu`.
- [ ] Unverified: `disassemble` of generator/async/class constructor functions and of module
  top level code, a watch on a property of a `Proxy`-wrapped or frozen object, performance with many
  watches.

Mark an item `[~]` when picking it up and delete it when its patch is committed.
- [ ] quickjs-libc: `js_os_poll` busy-spins when a read handler's fd is in a permanent
  POLLHUP/POLLERR state (deleted pty, closed peer socket): poll() returns ready every
  iteration, read() gives EOF, the JS handler is never unregistered/removed, so
  `js_std_loop` degrades to a ~20k–3000 iters/s no-op loop at 100% CPU (seen in
  `qjsm repl.js` after its pty died, and in the phalanx web server on a stale socket).
  Fix: drop (or close) an `os_rw_handlers` entry whose poll event includes POLLHUP/
  POLLNVAL/EOF read of 0; also consider a poll fallback to 100ms when no real event
  is pending. Observed 2025-11: two qjsm processes at 44–59% CPU killed after strace/gdb.

## debugger: speed while attached, and leftovers

- [ ] add a regression test to qjs-debugger/test: `pause` while attached with nothing set (tight loop and
  timer callbacks), then add and remove a breakpoint while the program runs
- [ ] a worker that connects through `QUICKJS_DEBUG_ADDRESS` after the listener is gone aborts on the `!ret`
  assertion in `js_debugger_connect()` (`quickjs-debugger-transport-unix.c`)
- [ ] `insn_repeat` in `js_debugger_check()` was there for stacked labels; check
  whether it now hides a repeated instruction breakpoint on a self-jump
