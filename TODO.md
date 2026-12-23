# TODO

(The older free-form list is in `TODO`.)

## Debugger: close the DAP feature gaps

Gaps found by comparing the adapter (`~/Sources/qjs-debugger/vscode-dap.js`) and the engine
(`quickjs-debugger.c`, hooks in `quickjs.c`) with the DAP spec. Currently supported: initialize,
launch, attach, configurationDone, disconnect, terminate, threads, setBreakpoints (+ log points),
setExceptionBreakpoints (one filter "exceptions", on/off), stackTrace, scopes, variables,
completions, evaluate, continue, pause, next, stepIn, stepOut.

Split of work: **E** = engine side (this repo: `quickjs-debugger.c/.h`, `quickjs.c`, new patch in
`patches/`), **A** = adapter side (qjs-debugger repo, `vscode-dap.js`, `server-adapter.js`,
`debugger.js`, README, `test/run.sh`; ask the `qjs-debugger` session). Every item needs a test and a
README/doc line. Do the engine part first, then the adapter part, one patch per group.

Engine protocol rules agreed so far:
- Breakpoint records keep the whole DAP object (`line`, `condition`, `hitCondition`, `logMessage`);
  the engine keeps per-record state (`hits`) on the record and carries it over when the same line is
  re-sent by `setBreakpoints`.
- New engine messages are additive; old adapters keep working (`stopOnException` stays a boolean).
- Evaluation inside a stop check must not re-enter the debugger (`is_debugging` guard) and an
  exception in a condition means "stop".

### Group 1: breakpoints and exceptions (do first)

1. [x] **Conditional breakpoints** (E+A). E: on a pc hit, find the record for the current line,
   evaluate `condition` in frame 0 with `js_debugger_evaluate`, stop only if truthy (error: stop).
   A: advertise `supportsConditionalBreakpoints`, pass `condition` through.
2. [x] **Hit counts** (E+A). E: count hits after the condition passes; `hitCondition` syntax of
   VS Code: `N`, `==N`, `>N`, `>=N`, `<N`, `<=N`, `%N`. A: `supportsHitConditionalBreakpoints`,
   pass `hitCondition`. Counters survive a re-send of the same breakpoints.
3. [x] **Uncaught-only exceptions** (E+A). E: in `js_debugger_exception`, decide "caught" by
   scanning the frames' value stacks for a `JS_TAG_CATCH_OFFSET` entry (check `JSStackFrame`
   for `cur_sp`); new `stopOnException` field (`uncaughtOnly`). Known limits: a throw in an async
   function counts as uncaught, `finally` counts as caught. A: second filter `uncaught`
   ("Uncaught Exceptions"), `supportsExceptionOptionsRequest` / `exceptionOptions` break modes
   (`never|always|unhandled|userUnhandled`).
4. [x] **exceptionInfo** (E+A). E: keep the thrown value of the last exception stop; new request
   returning `{exceptionId, description, breakMode, details{message,typeName,stackTrace}}`.
   A: `supportsExceptionInfoRequest`, map the request.
5. [x] **Function breakpoints** (E+A). E: breakpoint by function name (match on function name atom
   at function entry, filename:line reported back). A: `setFunctionBreakpoints`,
   `supportsFunctionBreakpoints`.

### Group 2: variables and sources

6. [x] **setVariable / setExpression** (E+A). E: write path for locals, closure vars and object
   properties (`variablesReference` -> pointer in `variable_pointers`), reuse `js_debugger_eval`
   with an assignment for locals; report the new value and type. A: `supportsSetVariable`,
   `supportsSetExpression`.
7. [x] **source / loadedSources** (E+A). E: request returning the text of a function's source
   (`JS_GetScriptOrModuleName`/function `source` bytes when the file does not exist: eval'd code,
   bundled or compiled-in modules via qjsc), a `sourceReference` id per such script. A: `source`
   request, `loadedSources` request + `loadedSource` events, `supportsLoadedSourcesRequest`.
8. [x] **modules** (E+A). E: list of loaded module names with paths (`JS_GetModuleName` walk of
   `rt->loaded_modules`). A: `modules` request, `module` events, `supportsModulesRequest`.
9. [x] **Output events** (A, small E). Forward the debuggee's stdout/stderr (spawned mode: pipe;
   attached mode: not available) as `output` events with category stdout/stderr; log points
   already use the console category. `console.log` capture needs no engine change when spawned.

### Group 3: execution control

10. [x] **Threads / thread events** (A, E exists). The engine already sends `ThreadEvent`
    (new/exited per JSContext); make the adapter forward them and answer `threads` with all live
    contexts; `stackTrace`/`scopes`/`evaluate` take `threadId` and the engine switches `info->ctx`.
11. [~] **stepInTargets / gotoTargets / goto** (E+A). E: list call sites on the current line
    (decode `OP_call*` positions via pc2line) for `stepInTargets`; `goto` = set the frame's
    `cur_pc` to the pc of a line in the same function (only same-frame, only when the stack depth
    at the target equals the current one). A: the three requests and capabilities
    (`supportsStepInTargetsRequest`, `supportsGotoTargetsRequest`). Also run-to-cursor in the
    adapter via a temporary one-shot breakpoint (no engine change).
12. [-] **restartFrame** (E+A). E: only safe for the top frame of a plain (non-generator,
    non-async) function with no pending try blocks: unwind to the call and re-invoke; refuse
    otherwise. A: `supportsRestartFrame`. Lower priority, may be dropped if too fragile.
13. [x] **restart** (A). Terminate and relaunch the launch configuration; no engine work.
    `supportsRestartRequest`.
14. [x] **Breakpoint locations** (E+A). E: given a file and line range, return the lines that
    have code (reuse the pc2line walk of `js_debugger_check_breakpoint`). A: `breakpointLocations`
    + `supportsBreakpointLocationsRequest`; also lets `setBreakpoints` report `verified:false`
    with a moved line instead of silently not binding.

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

### Order and rules

- Order: 1-4 (one engine patch `patches/011-debugger-conditions-exceptions.patch`), 5-9, 10-14,
  15-18. Each group: engine patch first, adapter change second, tests in both repos, then the
  adapter's capabilities list is updated in the same change as the request handler (never
  advertise what is not handled).
- The SIGUSR1 attach (patch 010) must keep working: new engine messages may only be sent after
  the client has used them (no new unsolicited events by default).
- Decide before 6, 17, 18 whether the engine protocol gets a version/capabilities handshake
  (`{"type":"capabilities"}` request) so a new adapter can detect an old engine.

### Status

- Groups 1 and 2 (items 1-9): done on both sides (engine patches 011-013 pushed; adapter in the qjs-debugger
  repo, tests pass, adapter commit is the user's).
- Group 3: done on both sides (engine patch 014 pushed; adapter reported done and tested, uncommitted in the
  qjs-debugger repo): items 10, 13, 14, and 11 without goto. Still `[~]`: 11 (`gotoTargets`/`goto`
  postponed, see below); 12 is dropped. Not verified: a second JSContext (multi-entry `threads`),
  restart with stopOnEntry, breakpointLocations fallback.
- Items 1-4, engine side: done and tested with a raw protocol client, in
  `patches/011-debugger-conditions-exceptions.patch` (uncommitted). Messages: breakpoint records may
  carry `condition` and `hitCondition`; `stopOnException` takes an extra `uncaughtOnly`; new request
  `exceptionInfo` (body: exceptionId, description, breakMode, details{typeName,message,stackTrace}).
  Uncaught-only stops where the exception escapes (outermost frame, stack of the throw is in
  `details.stackTrace`), not at the throw site. Still to do for 1-4: the adapter side (A) and
  a regression test in the repo. Item 5 (function breakpoints) not started.
- Item 5, engine side: done and tested, `patches/012-debugger-function-breakpoints.patch`
  (uncommitted). Message `{"type":"functionBreakpoints","breakpoints":[{name,condition,hitCondition}]}`
  replaces the whole list (hit counts carried over by name); matched at function entry by function name
  (`A.b` also matches `b`); stop reason `"function breakpoint"`. The engine cannot report
  verified/line back (the function may not be loaded yet): the adapter answers `verified:true`.
  When a line breakpoint is on the entry line, it wins and the function breakpoint is not counted.
- Items 6-8, engine side: done and tested with a raw client, `patches/013-debugger-variables-sources-modules.patch`
  (uncommitted). Engine requests (same envelope as evaluate): `setVariable` {variablesReference, name,
  value, frameId?} (scope references assign by evaluating `name = (value)` in that frame, object
  references set the property; the value is an expression), `setExpression` {frameId, expression, value},
  both answer {value,type,variablesReference} or {error}; `modules` -> [{name,native}] (loaded modules of
  the stopped context); `loadedSources` -> [{path,hasContent}]; `source` {path} -> {content} or {error}.
  Source text is kept only when QUICKJS_DEBUG_KEEP_SOURCE, QUICKJS_DEBUG_ADDRESS or
  QUICKJS_DEBUG_LISTEN_ADDRESS is set at startup (one copy per compiled script/module), so a process
  attached later via SIGUSR1 serves `source` only with QUICKJS_DEBUG_KEEP_SOURCE=1. Not done: engine
  events `module`/`loadedSource` (clients re-request), `this`/`<exception>` cannot be assigned.
  Open for 6-8: adapter side (A), sourceReference mapping for frames whose file does not exist, tests.
- Items 10, 11 (partly), 14, engine side: done and tested with a raw client,
  `patches/014-debugger-targets-locations-threads.patch` (uncommitted). Engine requests: `threads` ->
  [{id,name,stopped}] (all contexts of the runtime; id as in ThreadEvent; the stack is shared by the
  runtime, so only the stopped one has frames); `stepInTargets` {frameId} -> [{id (pc offset), line,
  label}] (the call ops on the frame's current line); `stepIn` with `targetId` runs to that call, then
  steps into it; `breakpointLocations` {path,line,endLine?} -> [{line}] (lines with code in the
  functions known for that file: frames, modules and their nested functions; code of a finished
  top-level script is not known). Open: adapter side (`threads` from the engine list, thread events,
  stepInTargets, stepIn targetId, breakpointLocations, run-to-cursor via a one-shot breakpoint,
  item 13 restart), tests.
- Item 11 not done: `gotoTargets`/`goto`: the interpreter keeps the pc in a local, and the value-stack
  depth at a target pc is not known at run time (the stack-size tables are freed after compilation),
  so a jump could corrupt the stack. Needs a compile-time table kept per function; postponed.
- Item 12 dropped: restartFrame needs to unwind the C stack of nested JS_CallInternal calls; not
  possible without redesigning the call path.
- Item 9 (output events): adapter only, not started.
- Rest: nothing started. When picking up: mark the item `[~]` (in progress), keep this list current,
  delete finished items when the patch is committed.
