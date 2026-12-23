# TODO

(The older free-form list is in `TODO`.)

## Debugger: remaining DAP feature gaps

Groups 1-4 engine side are done and documented in `doc/debugger.texi` (engine patches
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

### Group 4 adapter work (engine side done, patch 015, documented in `doc/debugger.texi`)

Engine requests/messages to wire in `~/Sources/qjs-debugger/vscode-dap.js` (ask the `qjs-debugger` session
after the engine patch is committed):

- [ ] `disassemble` (DAP `disassemble`, `supportsDisassembleRequest`). `instructionReference` of a frame
  is the `pc` of `stackTrace` (also give the frame `instructionPointerReference`). The engine returns the
  whole function with `offset`/`line`/`instruction`; map a window around `instructionReference` +
  `offset`/`instructionOffset`/`instructionCount` in the adapter.
- [ ] `setInstructionBreakpoints` (`supportsInstructionBreakpoints`) -> `instructionBreakpoints` message;
  `instructionReference` must carry `filename`, `function`, `line` of the `disassemble` answer plus the
  offset (e.g. a JSON string).
- [ ] `readMemory` / `writeMemory` (`supportsReadMemoryRequest`, `supportsWriteMemoryRequest`); DAP
  `memoryReference` is the engine's `memoryReference` of a `variables` entry, data is base64 as in DAP.
- [ ] `dataBreakpointInfo` / `setDataBreakpoints` (`supportsDataBreakpoints`). A client that adds a watch
  must re-send the ids of the active ones.
- [ ] Tests: `test/dap-features.js` cases for the four, README line, `doc/quickjs-debugger.md` (the
  engine protocol doc there still lacks group 4; sync it from `doc/debugger.texi`).

### Open: not started

- [ ] Stepping by instruction (`granularity: instruction` for next/stepIn): new step mode that stops at
  the next opcode check.
- [ ] Data breakpoints on frame locals (needs a different snapshot source than an object property).
- [ ] Unverified: data watches and instruction breakpoints after a late SIGUSR1 attach (running frames keep
  the non-debug dispatch), `disassemble` of generator/async/class constructor functions and of module
  top level code, a watch on a property of a `Proxy`-wrapped or frozen object, performance with many
  watches.

Mark an item `[~]` when picking it up and delete it when its patch is committed.
