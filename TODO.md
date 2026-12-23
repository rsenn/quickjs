# TODO

(The older free-form list is in `TODO`.)

## Debugger: remaining DAP feature gaps

Groups 1-3 are done and documented in `doc/debugger.texi` (engine patches
`patches/010`-`014`; adapter in `~/Sources/qjs-debugger`). Split of work: **E** = engine side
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

### Group 4: low level (last, probably partial)

15. [ ] **disassemble** (E+A). E: dump the opcodes of the frame's function with pc and line
    (reuse `dump_byte_code`'s tables from `quickjs-opcode.h`). A: `disassemble` request,
    `supportsDisassembleRequest`, `instructionReference` in `stackTrace` frames.
16. [ ] **instruction breakpoints** (E+A). E: breakpoints by pc offset (`debugger.breakpoints[pc]`
    already is a per-pc array). A: `setInstructionBreakpoints`, depends on 15.
17. [ ] **readMemory / writeMemory** (E+A). E: only for `ArrayBuffer`/`TypedArray` backing
    stores addressed by `memoryReference` from `variables`; bounds checked. A: the two requests,
    `supportsReadMemoryRequest`, `supportsWriteMemoryRequest`.
18. [ ] **Data breakpoints** (E+A). E: watch an object property: wrap `JS_SetProperty`/shape
    change hook for one `(object, atom)` pair (needs a hook in `quickjs.c` property set paths,
    off by default so the hot path stays fast). A: `dataBreakpointInfo`, `setDataBreakpoints`,
    `supportsDataBreakpoints`.

Order: 15-18 (patch `015-...` and following). Mark an item `[~]` when picking it up and delete it when
its patch is committed.
