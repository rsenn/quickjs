# CLAUDE.md

## After every task or fix

Do all of this without being asked, once per task or fix:

1. write a test for it and run it. Add the test to the test file that already covers the same facility
   (`tests/`, and for the debugger `~/Sources/qjs-debugger/test/`), create a new one only if there is none
2. re-install: `cmake --build build/x86_64-linux-gnu -j8 && cmake --install build/x86_64-linux-gnu`
3. commit and push (`origin`)

A change with nothing to test (docs, logs) skips the test. Do not commit while the tests fail, say so
instead. Commit only the files of the task, by name (the tree holds many untracked files).

## patches/

The fork keeps its changes as a numbered patch series.

- one patch per change: `patches/NNN-<topic>.patch`, `NNN` the next number after the highest (never reuse a
  gap); debugger topics start with `debugger-`
- content: `rtk proxy git diff --no-color --no-ext-diff <changed source and doc files>`; not `TODO.md`,
  `CLAUDE.md` or the patch itself
- check it before committing: `git apply -R --check patches/NNN-<topic>.patch`
- commit the patch together with the change it holds
- docs, logs and `TODO.md` only changes need no patch

## Debugger features

- split of work: the engine side is this repo (`quickjs-debugger.c/.h`, `quickjs.c`, a patch in `patches/`),
  the adapter side is `~/Sources/qjs-debugger` (ask the `qjs-debugger` session)
- engine part first, then the adapter; a feature group gets one engine patch
- every feature needs a test, a section in `doc/debugger.texi` and a README line
- never advertise a capability the adapter does not handle
- engine messages are additive, old adapters keep working
- no new unsolicited events by default, the SIGUSR1 attach must keep working
- evaluation in a stop check must not re-enter the debugger

## Build changes

Read `docs/build-and-CI.md` (goals and principles) before changing how this repo or a `qjs-*` project is
built.

## TODO.md

Mark an item `[~]` when picking it up and delete it when its patch is committed.
