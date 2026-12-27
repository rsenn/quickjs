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

## TODO.md

Mark an item `[~]` when picking it up and delete it when its patch is committed.
