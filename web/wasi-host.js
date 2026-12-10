/**
 * wasi-host.js - one browser WASI host for shish, QuickJS and phalanx.
 *
 * Implements wasi_snapshot_preview1, the wasi_tty seam, an in-memory
 * VFS, a tty line discipline and the SharedArrayBuffer rings.
 * ESM, no imports, no DOM, no Node API, no build step.
 * Runs in Bun, Node 22+, Chromium, Firefox and Safari.
 * Spec: doc/wasi-host.md, errnos are WASI preview1 numbers.
 *
 * Exports: createVfs, createHost, scriptedInput, ringInput, ringOutput,
 * ringPusher, ringDrain, VfsError.
 *
 * Ring: one SharedArrayBuffer, 32-byte header (Int32Array(8)) then
 * 65536 data bytes, 65568 bytes in all.
 */
/*
 * decisions where doc/wasi-host.md was silent or contradicted itself.
 *
 *   clock-only poll_oneoff   1 event after the wait, wasi-libc expects it
 *   echo of a newline        logical \n, OPOST renders \r\n
 *   tty read, interrupt      EINTR, the flag stays set for interrupted()
 *   TCSAFLUSH                drops host-queued input, not the ring
 *   rename(a, a)             0, a no-op
 *   O_CREAT, dangling link   ENOENT, no auto-create
 *   one tty per host         shared by every tty:true instance
 *   defaults                 args [], HOME /, PWD /, no input is EOF
 *   errnos                   fd_write(0) EBADF, fd_pread on 0-2 ESPIPE,
 *                            bad fd in poll_oneoff is an EBADF event
 *   scriptedInput            pauses use virtual time, no real sleeping
 */

const enc = new TextEncoder();
const dec = new TextDecoder();
const EMPTY = new Uint8Array(0);
const nowMs = () => performance.now();
const nowNs = () => BigInt(Date.now()) * 1000000n;

const E = {
  SUCCESS: 0,
  E2BIG: 1,
  EACCES: 2,
  EAGAIN: 6,
  EBADF: 8,
  EEXIST: 20,
  EFAULT: 21,
  EINTR: 27,
  EINVAL: 28,
  EIO: 29,
  EISDIR: 31,
  ELOOP: 32,
  ENAMETOOLONG: 37,
  ENOENT: 44,
  ENOMEM: 48,
  ENOSYS: 52,
  ENOTDIR: 54,
  ENOTEMPTY: 55,
  ENOTSUP: 58,
  ENOTTY: 59,
  EPERM: 63,
  EPIPE: 64,
  ESPIPE: 70,
  EXDEV: 75,
};
const CODE = {};
for(const k of Object.keys(E)) CODE[E[k]] = k;

/** thrown by the Vfs API: errno is the WASI errno, code its name */
export class VfsError extends Error {
  constructor(errno, msg) {
    super(msg || CODE[errno] || "errno " + errno);
    this.name = "VfsError";
    this.errno = errno;
    this.code = CODE[errno] || "EIO";
  }
}
const err = n => new VfsError(n);

/** private: proc_exit throws it, start() catches it, callers never see it */
class ExitSignal extends Error {
  constructor(code) {
    super("proc_exit(" + code + ")");
    this.name = "ExitSignal";
    this.code = code;
  }
}

/*
 * termios bits, Linux values. IXON 0x400, ONLCR 0x4, ECHOK 0x20 and
 * IEXTEN 0x8000 are kept by tcsetattr and tcgetattr but do nothing (7.8).
 */
const ICRNL = 0x100,
  OPOST = 0x1;
const ISIG = 0x1,
  ICANON = 0x2,
  ECHO = 0x8,
  ECHOE = 0x10,
  ECHONL = 0x40;
const VINTR = 0,
  VERASE = 2,
  VKILL = 3,
  VEOF = 4,
  VTIME = 5,
  VMIN = 6;
const APPEND = 1,
  NONBLOCK = 4;
const ALL_RIGHTS = 0x3fffffffn;
const STDIO_RIGHTS = ALL_RIGHTS & ~((1n << 2n) | (1n << 5n)); /* no FD_SEEK/FD_TELL: isatty() */
const DEV_TTY = 1n,
  DEV_VFS = 2n,
  DEV_PIPE = 3n;

const bytesOf = d => (typeof d === "string" ? enc.encode(d) : new Uint8Array(d));
const stamp = () => {
  const n = nowNs();
  return { atim: n, mtim: n, ctim: n };
};
/* bumped by every VFS mutation, so a host can tell when a snapshot is worth taking */
let REV = 0;
const touch = n => {
  n.mtim = nowNs();
  REV++;
};
const filetype = n => (!n ? 0 : n.type === "dir" ? 3 : n.type === "file" ? 4 : n.type === "symlink" ? 7 : n.type === "char" ? 2 : 0);

function chk(m, ptr, len) {
  if(!(ptr >= 0) || !(len >= 0) || ptr + len > m.length) throw err(E.EFAULT);
}

/* ------------------------------------------------------------------ *
 * VFS: nodes, path resolution (7.5.1), createVfs (7.9)
 * ------------------------------------------------------------------ */

function mkFile(t, data) {
  const b = bytesOf(data === undefined ? EMPTY : data);
  return { type: "file", ino: t.ino++, data: b, size: b.length, ...stamp() };
}

function mkDir(t, parent) {
  return { type: "dir", ino: t.ino++, entries: new Map(), parent, ...stamp() };
}

function mkLink(t, target) {
  return { type: "symlink", ino: t.ino++, target, ...stamp() };
}

function reserve(n, need) {
  if(need <= n.data.length) return;
  let cap = Math.max(64, n.data.length * 2);
  while(cap < need) cap *= 2;
  const b = new Uint8Array(cap);
  b.set(n.data.subarray(0, n.size));
  n.data = b;
}

function setSize(n, size) {
  reserve(n, size);
  if(size > n.size) n.data.fill(0, n.size, size);
  n.size = size;
  touch(n);
}

function writeAt(n, bytes, off) {
  if(n.sink) return; /* /dev/null: writes are discarded, size stays 0 */
  reserve(n, off + bytes.length);
  if(off > n.size) n.data.fill(0, n.size, off);
  n.data.set(bytes, off);
  if(off + bytes.length > n.size) n.size = off + bytes.length;
  touch(n);
}

function splitPath(p) {
  const parts = [];
  for(const seg of p.split("/")) {
    if(seg === "" || seg === ".") continue;
    if(enc.encode(seg).length > 255) throw err(E.ENAMETOOLONG);
    parts.push(seg);
  }
  return parts;
}

function walk(t, dir, parts, followFinal, st) {
  let cur = dir;
  for(let i = 0; i < parts.length; i++) {
    const name = parts[i],
      last = i === parts.length - 1;
    if(cur.type !== "dir") throw err(E.ENOTDIR);
    if(name === "..") {
      cur = cur.parent || t.root;
      continue;
    }
    let node = cur.entries.get(name);
    if(!node) throw err(E.ENOENT);
    if(node.type === "symlink" && (!last || followFinal)) {
      if(++st.hops > 40) throw err(E.ELOOP);
      const base = node.target.startsWith("/") ? t.root : cur;
      node = walk(t, base, splitPath(node.target), true, st);
    }
    if(!last && node.type !== "dir") throw err(E.ENOTDIR);
    cur = node;
  }
  return cur;
}

function resolve(t, dir, path, follow) {
  const start = path.startsWith("/") ? t.root : dir;
  return walk(t, start, splitPath(path), follow, { hops: 0 });
}

function parentOf(t, dir, path) {
  const parts = splitPath(path);
  if(!parts.length) throw err(E.EINVAL);
  const name = parts.pop();
  if(name === "..") throw err(E.EINVAL);
  const start = path.startsWith("/") ? t.root : dir;
  const parent = walk(t, start, parts, true, { hops: 0 });
  if(parent.type !== "dir") throw err(E.ENOTDIR);
  return { parent, name };
}

function openNode(t, dir, path, create, excl, trunc, wantDir, follow) {
  const parts = splitPath(path);
  const start = path.startsWith("/") ? t.root : dir;
  const st = { hops: 0 };
  if(!parts.length) {
    /* the path names dir itself */
    if(create && excl) throw err(E.EEXIST);
    if(wantDir && start.type !== "dir") throw err(E.ENOTDIR);
    if(trunc && start.type === "file") setSize(start, 0);
    return start;
  }
  const name = parts.pop();
  const parent = walk(t, start, parts, true, st);
  if(parent.type !== "dir") throw err(E.ENOTDIR);
  if(name === "..") {
    const n = parent.parent || t.root;
    if(create && excl) throw err(E.EEXIST);
    if(wantDir && n.type !== "dir") throw err(E.ENOTDIR);
    return n;
  }
  let node = parent.entries.get(name);
  if(create) {
    if(node) {
      if(excl) throw err(E.EEXIST);
      /*
       * CREAT without EXCL follows a final symlink even when dirflags says
       * not to. A dangling target gives ENOENT, no auto-create.
       */
      if(node.type === "symlink") node = walk(t, parent, splitPath(node.target), true, st);
    } else {
      node = mkFile(t);
      parent.entries.set(name, node);
      touch(parent);
    }
  } else {
    if(!node) throw err(E.ENOENT);
    if(node.type === "symlink" && follow) node = walk(t, parent, splitPath(node.target), true, st);
  }
  if(wantDir && node.type !== "dir") throw err(E.ENOTDIR);
  if(trunc && node.type === "file") setSize(node, 0);
  return node;
}

function isAncestor(a, n) {
  for(let p = n; p; p = p.parent) {
    if(p === a) return true;
    if(p === p.parent) break;
  }
  return false;
}

function renameNode(t, od, op, nd, np) {
  const a = parentOf(t, od, op),
    b = parentOf(t, nd, np);
  const src = a.parent.entries.get(a.name);
  if(!src) throw err(E.ENOENT);
  const dst = b.parent.entries.get(b.name);
  if(dst === src) return; /* rename(a, a) is a no-op (POSIX) */
  if(dst) {
    if(dst.type === "dir") {
      if(src.type !== "dir") throw err(E.EISDIR);
      if(dst.entries.size) throw err(E.ENOTEMPTY);
    } else if(src.type === "dir") throw err(E.ENOTDIR);
  }
  if(src.type === "dir" && isAncestor(src, b.parent)) throw err(E.EINVAL);
  a.parent.entries.delete(a.name);
  b.parent.entries.set(b.name, src);
  if(src.type === "dir") src.parent = b.parent;
  touch(a.parent);
  b.parent.mtim = a.parent.mtim;
}

function writeFilestat(d, ptr, n, dev) {
  d.setBigUint64(ptr, dev, true);
  d.setBigUint64(ptr + 8, BigInt(n.ino), true);
  d.setUint8(ptr + 16, filetype(n));
  d.setBigUint64(ptr + 24, 1n, true);
  d.setBigUint64(ptr + 32, BigInt(n.type === "file" ? n.size : 0), true);
  d.setBigUint64(ptr + 40, n.atim, true);
  d.setBigUint64(ptr + 48, n.mtim, true);
  d.setBigUint64(ptr + 56, n.ctim, true);
}

function install(vfs, p, v) {
  if(typeof v === "string" || v instanceof Uint8Array) {
    const i = p.lastIndexOf("/");
    if(i > 0) vfs.mkdir(p.slice(0, i), { recursive: true });
    vfs.writeFile(p, v);
  } else {
    vfs.mkdir(p, { recursive: true });
    const base = p.replace(/\/+$/, "");
    for(const k of Object.keys(v)) install(vfs, base + "/" + k, v[k]);
  }
}

/** in-memory tree, the tree member is internal to the WASI layer */
export function createVfs(init) {
  const t = { ino: 1, root: null };
  t.root = mkDir(t, null);
  t.root.parent = t.root;
  const R = t.root;
  const vfs = {
    tree: t,
    readFile(p) {
      const n = resolve(t, R, p, true);
      if(n.type === "dir") throw err(E.EISDIR);
      if(n.type !== "file") throw err(E.EINVAL);
      return n.data.slice(0, n.size);
    },

    writeFile(p, data) {
      const n = openNode(t, R, p, true, false, true, false, true);
      setSize(n, 0);
      writeAt(n, bytesOf(data), 0);
    },

    readdir(p) {
      const n = resolve(t, R, p, true);
      if(n.type !== "dir") throw err(E.ENOTDIR);
      return [...n.entries.keys()].sort();
    },

    stat(p) {
      const n = resolve(t, R, p, true);
      return { type: n.type, size: n.type === "file" ? n.size : 0, mtimeMs: Number(n.mtim / 1000000n), ino: n.ino };
    },

    mkdir(p, o) {
      const rec = !!(o && o.recursive),
        parts = splitPath(p);
      let cur = R;
      for(let i = 0; i < parts.length; i++) {
        const name = parts[i],
          last = i === parts.length - 1;
        if(name === "..") {
          cur = cur.parent || R;
          continue;
        }
        if(cur.type !== "dir") throw err(E.ENOTDIR);
        let n = cur.entries.get(name);
        if(!n) {
          if(!rec && !last) throw err(E.ENOENT);
          n = mkDir(t, cur);
          cur.entries.set(name, n);
          touch(cur);
        } else if(n.type !== "dir") {
          throw err(last ? E.EEXIST : E.ENOTDIR);
        } else if(!rec && last) throw err(E.EEXIST);
        cur = n;
      }
    },

    unlink(p) {
      const { parent, name } = parentOf(t, R, p);
      const n = parent.entries.get(name);
      if(!n) throw err(E.ENOENT);
      if(n.type === "dir") throw err(E.EISDIR);
      parent.entries.delete(name);
      touch(parent);
    },

    rmdir(p) {
      const { parent, name } = parentOf(t, R, p);
      const n = parent.entries.get(name);
      if(!n) throw err(E.ENOENT);
      if(n.type !== "dir") throw err(E.ENOTDIR);
      if(n.entries.size) throw err(E.ENOTEMPTY);
      parent.entries.delete(name);
      touch(parent);
    },

    rename(a, b) {
      renameNode(t, R, a, R, b);
    },

    symlink(target, p) {
      const { parent, name } = parentOf(t, R, p);
      if(parent.entries.has(name)) throw err(E.EEXIST);
      parent.entries.set(name, mkLink(t, target));
      touch(parent);
    },

    exists(p) {
      try {
        resolve(t, R, p, true);
        return true;
      } catch(e) {
        if(e instanceof VfsError) return false;
        throw e;
      }
    },

    /* the revision changes with every mutation, equal revisions mean equal trees */
    rev: () => REV,

    /* structured-clonable copy of the tree, devices left out:
     * { v: 1, nodes: [{ p: "/a/b", t: "file", d: Uint8Array, m: mtimeMs }, ...] }
     * t is file, dir or symlink, a symlink carries l (target) instead of d. */
    snapshot() {
      const nodes = [];
      const walk = (dir, base) => {
        for(const [name, n] of [...dir.entries].sort()) {
          const p = base + "/" + name;
          if(n.gen || n.sink) continue;
          const m = Number(n.mtim / 1000000n);
          if(n.type === "dir") {
            nodes.push({ p, t: "dir", m });
            walk(n, p);
          } else if(n.type === "symlink") nodes.push({ p, t: "symlink", l: n.target, m });
          else nodes.push({ p, t: "file", d: n.data.slice(0, n.size), m });
        }
      };
      walk(t.root, "");
      return { v: 1, nodes };
    },

    /* add the nodes of a snapshot, an existing node is replaced */
    restore(snap) {
      if(!snap || snap.v !== 1) throw err(E.EINVAL);
      for(const x of snap.nodes) {
        if(x.t === "dir") vfs.mkdir(x.p, { recursive: true });
        else if(x.t === "symlink") {
          const { parent, name } = parentOf(t, R, x.p);
          parent.entries.delete(name);
          vfs.symlink(x.l, x.p);
        } else {
          const i = x.p.lastIndexOf("/");
          if(i > 0) vfs.mkdir(x.p.slice(0, i), { recursive: true });
          vfs.writeFile(x.p, x.d);
        }
        const n = resolve(t, R, x.p, false);
        n.mtim = BigInt(x.m) * 1000000n;
      }
    },
  };
  /* default skeleton: /tmp for mktemp, /dev/null, /dev/zero, /dev/urandom */
  vfs.mkdir("/tmp");
  vfs.mkdir("/dev");
  const devices = {
    null: 0,
    zero: n => new Uint8Array(n),
    urandom: n => globalThis.crypto.getRandomValues(new Uint8Array(n)),
  };
  for(const name of Object.keys(devices)) {
    vfs.writeFile("/dev/" + name, EMPTY);
    const node = t.root.entries.get("dev").entries.get(name);
    node.sink = true;
    node.gen = devices[name]; /* a read returns at most 64 KiB */
  }
  if(init) for(const p of Object.keys(init)) install(vfs, p, init[p]);
  return vfs;
}

/* ------------------------------------------------------------------ *
 * SAB rings (7.7)
 * header words: 0 head, 1 tail, 2 waiting, 3 interrupt, 4 cols, 5 rows,
 *   6 closed, 7 reserved
 * data: 65536 bytes at offset 32
 * ------------------------------------------------------------------ */

const RING_DATA = 65536,
  RING_OFF = 32,
  RING_TOTAL = RING_OFF + RING_DATA;
const HEAD = 0,
  TAIL = 1,
  WAITING = 2,
  INTR = 3,
  COLS = 4,
  ROWS = 5,
  CLOSED = 6;
const ringViews = sab => ({ h: new Int32Array(sab, 0, 8), d: new Uint8Array(sab, RING_OFF, RING_DATA) });
const report = (rows, cols) => enc.encode("\x1b[8;" + rows + ";" + cols + "t");
/* bell: one Int32Array(SharedArrayBuffer(4)) per host; every writer into a ring that host reads rings it,
 * so poll_oneoff can wait for any of several rings on one address */
const ringBell = bell => {
  if(!bell) return;
  Atomics.add(bell, 0, 1);
  Atomics.notify(bell, 0);
};

function ringCopyOut(d, tail, n) {
  const out = new Uint8Array(n),
    start = tail & (RING_DATA - 1);
  const first = Math.min(n, RING_DATA - start);
  out.set(d.subarray(start, start + first), 0);
  if(n > first) out.set(d.subarray(0, n - first), first);
  return out;
}

function ringCopyIn(d, head, bytes) {
  const n = bytes.length,
    start = head & (RING_DATA - 1);
  const first = Math.min(n, RING_DATA - start);
  d.set(bytes.subarray(0, first), start);
  if(n > first) d.set(bytes.subarray(first), 0);
}

/** blocking wait, busy-waits where Atomics.wait is not allowed */
function makeSleeper() {
  let cell = null;
  return function sleepMs(ms) {
    const end = nowMs() + ms;
    try {
      if(!cell) cell = new Int32Array(new SharedArrayBuffer(4));
      for(;;) {
        const left = end - nowMs();
        if(left <= 0) return;
        Atomics.wait(cell, 0, 0, left);
      }
    } catch(e) {
      /* no Atomics.wait on the page main thread: busy-wait, tests only */
      while(nowMs() < end) {
        /* spin */
      }
    }
  };
}

/** worker side: reads the input ring */
export function ringInput(sab) {
  const { h, d } = ringViews(sab);
  const used = () => (Atomics.load(h, HEAD) - Atomics.load(h, TAIL)) | 0;
  function takeSome(max) {
    const tail = Atomics.load(h, TAIL);
    const n = Math.min(max, used());
    if(n <= 0) return null;
    const out = ringCopyOut(d, tail, n);
    Atomics.add(h, TAIL, n);
    Atomics.notify(h, TAIL);
    return out;
  }

  /* inputWait: the guest waits for keys, so a pushed Ctrl-C stays a byte.
   * a clock wait leaves WAITING at 0, a pushed Ctrl-C then raises the flag. */
  function waitHead(ms, inputWait = true) {
    const observed = Atomics.load(h, HEAD);
    if(used() > 0 || Atomics.load(h, CLOSED)) return;
    if(inputWait) Atomics.store(h, WAITING, 1);
    try {
      Atomics.wait(h, HEAD, observed, ms < 0 ? Infinity : ms);
    } finally {
      if(inputWait) Atomics.store(h, WAITING, 0);
    }
  }

  return {
    /* bytes queued now */
    available: used,

    /* the reading end goes away: a blocked or later writer gets false */
    close() {
      Atomics.store(h, CLOSED, 1);
      Atomics.notify(h, TAIL);
    },

    read(max, timeoutMs) {
      const end = timeoutMs < 0 ? Infinity : nowMs() + timeoutMs;
      for(;;) {
        const out = takeSome(max);
        if(out) return out;
        if(Atomics.load(h, CLOSED)) return null;
        const left = end === Infinity ? -1 : Math.max(0, end - nowMs());
        if(left === 0) return EMPTY;
        waitHead(left);
      }
    },

    ready(timeoutMs) {
      const end = timeoutMs < 0 ? Infinity : nowMs() + timeoutMs;
      for(;;) {
        if(used() > 0 || Atomics.load(h, CLOSED)) return true;
        const left = end === Infinity ? -1 : Math.max(0, end - nowMs());
        if(left === 0) return false;
        waitHead(left);
      }
    },

    sleep(ms) {
      const end = nowMs() + Math.max(0, ms);
      for(;;) {
        if(Atomics.load(h, INTR)) return true;
        const left = end - nowMs();
        if(left <= 0) return false;
        waitHead(left, false);
      }
    },

    flag: {
      peek: () => Atomics.load(h, INTR) !== 0,
      take: () => Atomics.exchange(h, INTR, 0) !== 0,
      raise: () => {
        Atomics.store(h, INTR, 1);
        Atomics.notify(h, HEAD);
      },
    },
  };
}

/** worker side: blocking write to the output ring; false when the reader closed it. write.close() is EOF */
export function ringOutput(sab, bell) {
  const { h, d } = ringViews(sab);
  function write(bytes) {
    const b = typeof bytes === "string" ? enc.encode(bytes) : bytes;
    let off = 0;
    while(off < b.length) {
      if(Atomics.load(h, CLOSED)) return false;
      const head = Atomics.load(h, HEAD),
        tail = Atomics.load(h, TAIL);
      const free = RING_DATA - ((head - tail) | 0);
      if(free <= 0) {
        Atomics.wait(h, TAIL, tail, Infinity);
        continue;
      }
      const n = Math.min(free, b.length - off);
      ringCopyIn(d, head, b.subarray(off, off + n));
      Atomics.add(h, HEAD, n);
      Atomics.notify(h, HEAD);
      ringBell(bell);
      off += n;
    }
    return true;
  }

  write.close = () => {
    Atomics.store(h, CLOSED, 1);
    Atomics.notify(h, HEAD);
    ringBell(bell);
  };
  return write;
}

/** main-thread side: push keys, resize, interrupt, close; an abort of signal is interrupt() */
export function ringPusher(sab, signal, bell) {
  const { h, d } = ringViews(sab);
  const interrupt = () => {
    Atomics.store(h, INTR, 1);
    Atomics.notify(h, HEAD);
    ringBell(bell);
  };
  if(signal) signal.aborted ? interrupt() : signal.addEventListener("abort", interrupt, { once: true });
  function push(bytes) {
    let b = typeof bytes === "string" ? enc.encode(bytes) : bytes;
    /* the guest is busy: Ctrl-C is a signal, not a byte (cooked ISIG, like a tty driver) */
    if(b.includes(3) && Atomics.load(h, WAITING) === 0) {
      Atomics.store(h, INTR, 1);
      b = b.filter(x => x !== 3);
    }
    const head = Atomics.load(h, HEAD),
      tail = Atomics.load(h, TAIL);
    const free = RING_DATA - ((head - tail) | 0);
    const n = Math.max(0, Math.min(free, b.length)); /* main thread drops the rest */
    if(n > 0) {
      ringCopyIn(d, head, b.subarray(0, n));
      Atomics.add(h, HEAD, n);
    }
    Atomics.notify(h, HEAD);
    ringBell(bell);
  }

  return {
    push,
    resize(rows, cols) {
      Atomics.store(h, COLS, cols);
      Atomics.store(h, ROWS, rows);
      push(report(rows, cols));
    },

    interrupt,

    close() {
      Atomics.store(h, CLOSED, 1);
      Atomics.notify(h, HEAD);
      Atomics.notify(h, TAIL);
      ringBell(bell);
    },
  };
}

/** main-thread side: drain the output ring into cb(bytes) */
export function ringDrain(sab, cb) {
  const { h, d } = ringViews(sab);
  let stopped = false,
    timer = 0;
  const hasAsync = typeof Atomics.waitAsync === "function";
  function drain() {
    for(;;) {
      const tail = Atomics.load(h, TAIL);
      const n = (Atomics.load(h, HEAD) - tail) | 0;
      if(n <= 0) return;
      const out = ringCopyOut(d, tail, n);
      Atomics.add(h, TAIL, n);
      Atomics.notify(h, TAIL);
      cb(out);
      if(stopped) return;
    }
  }

  function loop() {
    if(stopped) return;
    drain();
    if(stopped) return;
    if(hasAsync) {
      const r = Atomics.waitAsync(h, HEAD, Atomics.load(h, HEAD), Infinity);
      if(r.async) r.value.then(loop);
      else timer = setTimeout(loop, 0);
    } else timer = setTimeout(loop, 10);
  }

  loop();
  return {
    stop() {
      stopped = true;
      if(timer) clearTimeout(timer);
    },
  };
}

/** test helper (7.7): items are strings, byte arrays or pauses in ms */
export function scriptedInput(items) {
  const q = (items || []).map(it => (typeof it === "number" ? { pause: it, left: it } : { bytes: typeof it === "string" ? enc.encode(it) : it }));
  let i = 0,
    pos = 0,
    local = 0;
  function skipPauses(budget) {
    while(i < q.length && q[i].pause !== undefined) {
      const it = q[i];
      if(budget === 0) return false;
      const use = budget < 0 ? it.left : Math.min(budget, it.left);
      it.left -= use;
      if(budget > 0) budget -= use;
      if(it.left > 0) return false;
      i++;
    }
    return true;
  }

  return {
    read(max, timeoutMs) {
      if(!skipPauses(timeoutMs)) return EMPTY;
      if(i >= q.length) return null;
      const b = q[i].bytes,
        n = Math.min(max, b.length - pos);
      const out = b.slice(pos, pos + n);
      pos += n;
      if(pos >= b.length) {
        i++;
        pos = 0;
      }
      return out;
    },

    ready(timeoutMs) {
      return skipPauses(timeoutMs);
    },

    flag: {
      peek: () => local !== 0,
      take: () => {
        const v = local !== 0;
        local = 0;
        return v;
      },
      raise: () => {
        local = 1;
      },
    },
  };
}

/* ------------------------------------------------------------------ *
 * Line discipline (7.8), one tty per host shared by tty:true instances
 * ------------------------------------------------------------------ */

function popCodePoint(a) {
  if(!a.length) return;
  a.pop();
  while(a.length && (a[a.length - 1] & 0xc0) === 0x80) a.pop();
}

function codePoints(a) {
  let n = 0;
  for(const b of a) if((b & 0xc0) !== 0x80) n++;
  return n;
}

function matchReport(b) {
  if(b.length < 6 || b[0] !== 0x1b || b[1] !== 0x5b) return null;
  const m = /^\x1b\[8;(\d+);(\d+)t/.exec(dec.decode(b.subarray(0, Math.min(b.length, 32))));
  return m ? { rows: +m[1], cols: +m[2], len: m[0].length } : null;
}

function makeTty(input, size, onStdout, onIdle) {
  const cc = new Uint8Array(32);
  cc[VINTR] = 3;
  cc[1] = 28;
  cc[VERASE] = 127;
  cc[VKILL] = 21;
  cc[VEOF] = 4;
  cc[VTIME] = 0;
  cc[VMIN] = 1;
  let local = 0;
  const flag = input.flag || {
    peek: () => local !== 0,
    take: () => {
      const v = local !== 0;
      local = 0;
      return v;
    },
    raise: () => {
      local = 1;
    },
  };
  const t = {
    iflag: 0x0500,
    oflag: 0x0005,
    cflag: 0x00bf,
    lflag: 0x803b,
    cc,
    queue: [],
    partial: [],
    reports: [],
    eof: false,
    inbuf: EMPTY,
    inpos: 0,
    flag,
  };
  /*
   * echo emits a logical \n and OPOST renders CRLF, so a newline echoes
   * as \r\n, never \r\r\n (7.8)
   */
  function write(bytes) {
    if(!onStdout) return;
    let out = bytes;
    if(t.oflag & OPOST) {
      let extra = 0;
      for(const b of bytes) if(b === 10) extra++;
      if(extra) {
        out = new Uint8Array(bytes.length + extra);
        let j = 0;
        for(const b of bytes) {
          if(b === 10) out[j++] = 13;
          out[j++] = b;
        }
      }
    }
    onStdout(out);
  }

  const echoByte = b => write(new Uint8Array([b]));
  const echoCtl = b => write(new Uint8Array([94, b + 64]));
  const erase = () => write(enc.encode("\b \b"));
  function flush() {
    t.queue.length = 0;
    t.partial.length = 0;
    t.inbuf = EMPTY;
    t.inpos = 0;
  }

  function processByte(b) {
    if(t.iflag & ICRNL && b === 13) b = 10;
    if(t.lflag & ISIG && b === t.cc[VINTR]) {
      flag.raise();
      if(t.lflag & ECHO) write(enc.encode("^C\n"));
      flush();
      return;
    }
    if(!(t.lflag & ICANON)) {
      if(b === 3) flag.take(); /* raw 0x03 goes to the guest (7.7) */
      t.queue.push(new Uint8Array([b]));
      if(t.lflag & ECHO) {
        if(b < 0x20 && b !== 9) echoCtl(b);
        else echoByte(b);
      }
      return;
    }
    const P = t.partial,
      echo = (t.lflag & ECHO) !== 0;
    if(b === t.cc[VERASE] || b === 8) {
      if(P.length) {
        popCodePoint(P);
        if(echo && t.lflag & ECHOE) erase();
      }
      return;
    }
    if(b === t.cc[VKILL]) {
      const n = codePoints(P);
      P.length = 0;
      if(echo && t.lflag & ECHOE) for(let i = 0; i < n; i++) erase();
      return;
    }
    if(b === t.cc[VEOF]) {
      if(P.length) t.queue.push(new Uint8Array(P));
      else t.queue.push(null); /* one-shot EOF mark */
      P.length = 0;
      return;
    }
    if(b === 10) {
      P.push(10);
      t.queue.push(new Uint8Array(P));
      P.length = 0;
      if(echo || t.lflag & ECHONL) write(new Uint8Array([10]));
      return;
    }
    P.push(b);
    if(echo) {
      if(b < 0x20 && b !== 9) echoCtl(b);
      else echoByte(b);
    }
  }

  function fill(ms) {
    for(;;) {
      if(t.inpos < t.inbuf.length) return true;
      if(t.eof) return false;
      if(ms !== 0 && onIdle) onIdle();
      const chunk = input.read(4096, ms);
      if(chunk === null) {
        t.eof = true;
        return false;
      }
      if(chunk.length === 0) return false;
      let b = chunk;
      if(t.lflag & ICANON) {
        const r = matchReport(b);
        if(r) {
          size.rows = r.rows;
          size.cols = r.cols;
          b = b.subarray(r.len);
        }
      }
      if(b.length === 0) continue;
      t.inbuf = b;
      t.inpos = 0;
      return true;
    }
  }

  function pump(end) {
    for(;;) {
      if(t.queue.length || t.eof) return true;
      if(t.reports.length) {
        const rep = t.reports.shift();
        if(t.lflag & ICANON) continue; /* cooked: swallow the report */
        t.queue.push(rep);
        return true;
      }
      const left = end === Infinity ? -1 : Math.max(0, end - nowMs());
      if(!fill(left)) return false;
      while(t.inpos < t.inbuf.length) {
        processByte(t.inbuf[t.inpos++]);
        if(t.lflag & ICANON && t.queue.length) break;
      }
    }
  }

  function take(max, one) {
    let avail = 0;
    for(const it of t.queue) {
      if(it === null) break;
      avail += it.length;
      if(one) break;
    }
    const n = Math.min(max, avail),
      out = new Uint8Array(n);
    let o = 0;
    while(o < n) {
      const it = t.queue[0],
        k = Math.min(it.length, n - o);
      out.set(it.subarray(0, k), o);
      o += k;
      if(k === it.length) t.queue.shift();
      else t.queue[0] = it.subarray(k);
    }
    return out;
  }

  function available() {
    let n = 0;
    for(const it of t.queue) {
      if(it === null) break;
      n += it.length;
    }
    return n;
  }

  t.write = write;
  t.flush = flush;
  t.available = available;
  t.ready = timeoutMs => pump(timeoutMs < 0 ? Infinity : nowMs() + timeoutMs);
  t.read = (max, timeoutMs) => {
    const cooked = (t.lflag & ICANON) !== 0;
    let end;
    if(cooked || t.cc[VMIN] >= 1) end = timeoutMs < 0 ? Infinity : nowMs() + timeoutMs;
    else if(t.cc[VTIME] === 0) end = nowMs();
    else end = nowMs() + t.cc[VTIME] * 100;
    pump(end);
    if(!t.queue.length) return EMPTY; /* timeout or sticky EOF */
    if(t.queue[0] === null) {
      t.queue.shift();
      return EMPTY;
    }
    return take(max, cooked);
  };
  return t;
}

/* ------------------------------------------------------------------ *
 * Host, spawn, WASI imports (7.2 - 7.6)
 * ------------------------------------------------------------------ */

function guard(fn) {
  return function(...a) {
    try {
      return fn(...a);
    } catch(e) {
      if(e instanceof VfsError) return e.errno;
      throw e;
    }
  };
}

function iovList(d, m, ptr, n) {
  chk(m, ptr, n * 8);
  const out = [];
  for(let i = 0; i < n; i++) {
    const p = d.getUint32(ptr + i * 8, true),
      l = d.getUint32(ptr + i * 8 + 4, true);
    chk(m, p, l);
    out.push({ ptr: p, len: l });
  }
  return out;
}

function gather(m, iov) {
  let total = 0;
  for(const x of iov) total += x.len;
  const out = new Uint8Array(total);
  let o = 0;
  for(const x of iov) {
    out.set(m.subarray(x.ptr, x.ptr + x.len), o);
    o += x.len;
  }
  return out;
}

function scatter(m, iov, data) {
  let o = 0;
  for(const x of iov) {
    if(o >= data.length) break;
    const n = Math.min(x.len, data.length - o);
    m.set(data.subarray(o, o + n), x.ptr);
    o += n;
  }
  return o;
}

export function createHost(opts = {}) {
  const vfs = opts.vfs || createVfs();
  const tree = vfs.tree;
  /* no input given: stdin is permanently closed */
  const input = opts.input || { read: () => null, ready: () => true };
  const onStdout = opts.onStdout,
    onStderr = opts.onStderr;
  const size = { rows: (opts.size && opts.size.rows) || 24, cols: (opts.size && opts.size.cols) || 80 };
  const sleepMs = makeSleeper();
  const bell = opts.bell || null;
  let lastMono = 0n;
  /* one tty per host (termios, discipline), shared by tty:true instances */
  /* onPersist(snapshot) runs when the guest waits for input and when it ends, if the tree changed */
  let persisted = vfs.rev();
  const persist = () => {
    if(!opts.onPersist || vfs.rev() === persisted) return;
    persisted = vfs.rev();
    opts.onPersist(vfs.snapshot());
  };
  const tty = makeTty(input, size, onStdout, persist);
  tty.reports.push(report(size.rows, size.cols));

  function monoNs() {
    let v = BigInt(Math.round(nowMs() * 1e6));
    if(v < lastMono) v = lastMono;
    lastMono = v;
    return v;
  }

  const clockNs = id => (id === 0 ? nowNs() : monoNs());

  async function spawn(bytes, o = {}) {
    /* no args means argc 0, HOME defaults to /, PWD to / */
    const args = o.args || [],
      env = o.env || {},
      isTty = !!o.tty;
    const fds = new Map();
    for(let i = 0; i < 3; i++) fds.set(i, { node: null, offset: 0, flags: 0 });
    fds.set(3, { node: tree.root, offset: 0, flags: 0, preopenName: "/" });
    let memory = null;
    const dv = () => new DataView(memory.buffer);
    const u8 = () => new Uint8Array(memory.buffer);
    const str = (ptr, len) => {
      chk(u8(), ptr, len);
      return dec.decode(u8().subarray(ptr, ptr + len));
    };
    const getFd = fd => {
      const f = fds.get(fd);
      if(!f) throw err(E.EBADF);
      return f;
    };
    const dirNode = fd => {
      const f = getFd(fd);
      if(fd === 3) return tree.root;
      if(!f.node || f.node.type !== "dir") throw err(E.ENOTDIR);
      return f.node;
    };
    function allocFd(f) {
      let n = 4;
      while(fds.has(n)) n++;
      fds.set(n, f);
      return n;
    }

    /* p = {read?: {read, ready, available, close?}, write?: (bytes) => bool with .close?}; returns the fd.
     * a read end needs opts.bell, the host waits for it in poll_oneoff */
    function addPipe(p) {
      if(p.read && !bell) throw new Error("wasi-host: a pipe with a read end needs opts.bell");
      return allocFd({ node: null, offset: 0, flags: 0, pipe: p });
    }

    function envList() {
      const m = new Map([
        ["HOME", "/"],
        ["PWD", "/"],
        ["COLUMNS", String(size.cols)],
        ["LINES", String(size.rows)],
      ]);
      for(const k of Object.keys(env)) m.set(k, String(env[k]));
      return [...m].map(([k, v]) => k + "=" + v);
    }

    function sizesGet(list, cntPtr, sizePtr) {
      const d = dv();
      let n = 0;
      for(const s of list) n += enc.encode(s).length + 1;
      d.setUint32(cntPtr, list.length, true);
      d.setUint32(sizePtr, n, true);
      return 0;
    }

    function listGet(list, argvPtr, bufPtr) {
      const d = dv(),
        m = u8();
      let p = bufPtr;
      for(let i = 0; i < list.length; i++) {
        const b = enc.encode(list[i]);
        chk(m, p, b.length + 1);
        d.setUint32(argvPtr + i * 4, p, true);
        m.set(b, p);
        m[p + b.length] = 0;
        p += b.length + 1;
      }
      return 0;
    }

    function readRegular(f, total, offset) {
      if(!f.node) throw err(E.EBADF);
      if(f.node.type === "dir") throw err(E.EISDIR);
      if(f.node.type !== "file") throw err(E.EINVAL);
      if(f.node.gen) return f.node.gen(Math.min(total, 65536));
      const end = Math.min(f.node.size, offset + total);
      return f.node.data.subarray(Math.min(offset, f.node.size), Math.max(Math.min(offset, f.node.size), end));
    }

    function readyList(subs) {
      const out = [];
      for(const s of subs) {
        if(s.tag === 0) {
          if(clockNs(s.id) >= s.deadline) out.push({ s, error: 0, nbytes: 0n });
          continue;
        }
        const f = fds.get(s.fd);
        if(!f) {
          out.push({ s, error: E.EBADF, nbytes: 0n });
          continue;
        }
        if(s.fd <= 2) {
          if(s.tag === 2 && (s.fd === 1 || s.fd === 2)) {
            out.push({ s, error: 0, nbytes: 0n });
            continue;
          }
          if(s.tag === 1 && s.fd === 0) {
            if(!isTty) {
              out.push({ s, error: 0, nbytes: 0n });
              continue;
            }
            if(tty.ready(0)) out.push({ s, error: 0, nbytes: BigInt(tty.available()) });
            continue;
          }
          /* reading fd 1 or 2, or writing fd 0, gives an EBADF event */
          out.push({ s, error: E.EBADF, nbytes: 0n });
          continue;
        }
        if(f.pipe) {
          /* a write end is always ready: write() may wait for the reader when the ring is full */
          const p = s.tag === 1 ? f.pipe.read : f.pipe.write;
          if(!p) out.push({ s, error: E.EBADF, nbytes: 0n });
          else if(s.tag === 2) out.push({ s, error: 0, nbytes: 0n });
          else if(p.ready(0)) out.push({ s, error: 0, nbytes: BigInt(p.available()) });
          continue;
        }
        if(!f.node || f.node.type === "char") {
          out.push({ s, error: E.EBADF, nbytes: 0n });
          continue;
        }
        if(s.tag === 2) {
          out.push({ s, error: 0, nbytes: 0n });
          continue;
        }
        if(f.node.type === "dir") {
          out.push({ s, error: E.EISDIR, nbytes: 0n });
          continue;
        }
        out.push({ s, error: 0, nbytes: BigInt(Math.max(0, f.node.size - f.offset)) });
      }
      return out;
    }

    const wasi = {
      args_sizes_get(c, s) {
        return sizesGet(args, c, s);
      },

      args_get(a, b) {
        return listGet(args, a, b);
      },

      environ_sizes_get(c, s) {
        return sizesGet(envList(), c, s);
      },

      environ_get(a, b) {
        return listGet(envList(), a, b);
      },

      clock_time_get(id, precision, timePtr) {
        let ns;
        if(id === 0) ns = nowNs();
        else if(id === 1 || id === 2 || id === 3) ns = monoNs();
        else return E.EINVAL;
        dv().setBigUint64(timePtr, ns, true);
        return 0;
      },

      random_get(buf, len) {
        const m = u8();
        chk(m, buf, len);
        for(let o = 0; o < len; o += 65536)
          globalThis.crypto.getRandomValues(m.subarray(buf + o, buf + Math.min(len, o + 65536)));
        return 0;
      },

      proc_exit(code) {
        throw new ExitSignal(code);
      },

      fd_close(fd) {
        if(fd <= 3) return 0;
        const f = getFd(fd);
        if(f.pipe) {
          if(f.pipe.read && f.pipe.read.close) f.pipe.read.close();
          if(f.pipe.write && f.pipe.write.close) f.pipe.write.close();
        }
        fds.delete(fd);
        return 0;
      },

      fd_fdstat_get(fd, ptr) {
        const f = getFd(fd),
          d = dv();
        chk(u8(), ptr, 24);
        u8().fill(0, ptr, ptr + 24);
        const rights = fd <= 2 || f.pipe ? STDIO_RIGHTS : ALL_RIGHTS;
        d.setUint8(ptr, fd <= 2 ? 2 : filetype(f.node)); /* a pipe has no node: unknown, so isatty() is false */
        d.setUint16(ptr + 2, f.flags & 0xffff, true);
        d.setBigUint64(ptr + 8, rights, true);
        d.setBigUint64(ptr + 16, rights, true);
        return 0;
      },

      fd_fdstat_set_flags(fd, flags) {
        const f = getFd(fd);
        f.flags = flags & 0xffff;
        return 0;
      },

      fd_filestat_get(fd, ptr) {
        const f = getFd(fd);
        chk(u8(), ptr, 64);
        u8().fill(0, ptr, ptr + 64);
        if(fd <= 2) writeFilestat(dv(), ptr, { type: "char", ino: fd, size: 0, ...stamp() }, DEV_TTY);
        else if(f.pipe) writeFilestat(dv(), ptr, { type: "pipe", ino: fd, size: 0, ...stamp() }, DEV_PIPE);
        else writeFilestat(dv(), ptr, f.node, DEV_VFS);
        return 0;
      },

      fd_filestat_set_size(fd, sizeArg) {
        const f = getFd(fd);
        /* only regular files can be resized */
        if(!f.node || f.node.type !== "file") return f.node && f.node.type === "dir" ? E.EISDIR : E.EINVAL;
        const n = Number(sizeArg);
        if(n < 0) return E.EINVAL;
        setSize(f.node, n);
        return 0;
      },

      fd_prestat_get(fd, ptr) {
        if(fd !== 3) return E.EBADF;
        chk(u8(), ptr, 8);
        u8().fill(0, ptr, ptr + 8);
        const d = dv();
        d.setUint8(ptr, 0);
        d.setUint32(ptr + 4, 1, true);
        return 0;
      },

      fd_prestat_dir_name(fd, ptr, len) {
        if(fd !== 3) return E.EBADF;
        if(len < 1) return E.EINVAL;
        chk(u8(), ptr, 1);
        u8()[ptr] = 47;
        return 0;
      },

      fd_read(fd, iovs, iovsLen, nreadPtr) {
        const f = getFd(fd),
          d = dv(),
          m = u8();
        const iov = iovList(d, m, iovs, iovsLen);
        let total = 0;
        for(const x of iov) total += x.len;
        let data;
        if(fd === 0) {
          if(!isTty) data = EMPTY;
          else {
            data = tty.read(total, f.flags & NONBLOCK ? 0 : -1);
            /* a pending interrupt with no data gives EINTR (POSIX) */
            if(data.length === 0 && tty.flag.peek()) return E.EINTR;
          }
        } else if(f.pipe) {
          if(!f.pipe.read) return E.EBADF;
          const nb = (f.flags & NONBLOCK) !== 0;
          /* null is EOF, an empty result on a non-blocking read is EAGAIN */
          data = total === 0 ? EMPTY : f.pipe.read.read(total, nb ? 0 : -1);
          if(data === null) data = EMPTY;
          else if(data.length === 0 && nb && total > 0) return E.EAGAIN;
        } else {
          data = readRegular(f, total, f.offset);
          f.offset += data.length;
        }
        const n = scatter(m, iov, data);
        d.setUint32(nreadPtr, n, true);
        return 0;
      },

      fd_pread(fd, iovs, iovsLen, offset, nreadPtr) {
        const f = getFd(fd),
          d = dv(),
          m = u8();
        if(fd <= 2 || f.pipe) return E.ESPIPE;
        const iov = iovList(d, m, iovs, iovsLen);
        let total = 0;
        for(const x of iov) total += x.len;
        const data = readRegular(f, total, Number(offset));
        const n = scatter(m, iov, data);
        d.setUint32(nreadPtr, n, true);
        return 0;
      },

      fd_write(fd, iovs, iovsLen, nwrittenPtr) {
        const f = getFd(fd),
          d = dv(),
          m = u8();
        const iov = iovList(d, m, iovs, iovsLen);
        const bytes = gather(m, iov);
        if(fd === 1 || fd === 2) {
          if(isTty) tty.write(bytes);
          else if(fd === 1 ? onStdout : onStderr) (fd === 1 ? onStdout : onStderr)(bytes);
        } else if(fd === 0) {
          return E.EBADF; /* stdin is not writable */
        } else if(f.pipe) {
          if(!f.pipe.write) return E.EBADF;
          if(f.pipe.write(bytes) === false) return E.EPIPE;
        } else {
          if(!f.node) return E.EBADF;
          if(f.node.type === "dir") return E.EISDIR;
          if(f.node.type !== "file") return E.EINVAL;
          const off = f.flags & APPEND ? f.node.size : f.offset;
          writeAt(f.node, bytes, off);
          f.offset = off + bytes.length;
        }
        d.setUint32(nwrittenPtr, bytes.length, true);
        return 0;
      },

      fd_seek(fd, offset, whence, newoffsetPtr) {
        const f = getFd(fd);
        if(fd <= 2 || f.pipe) return E.ESPIPE;
        if(whence > 2) return E.EINVAL;
        const end = f.node && f.node.type === "file" ? f.node.size : 0;
        const base = whence === 0 ? 0 : whence === 1 ? f.offset : end;
        const pos = base + Number(offset);
        if(pos < 0) return E.EINVAL;
        f.offset = pos;
        dv().setBigUint64(newoffsetPtr, BigInt(pos), true);
        return 0;
      },

      fd_readdir(fd, buf, bufLen, cookie, bufusedPtr) {
        const f = getFd(fd),
          d = dv(),
          m = u8();
        if(!f.node || f.node.type !== "dir") return f.node ? E.ENOTDIR : E.EBADF;
        chk(m, buf, bufLen);
        const node = f.node;
        const names = [".", "..", ...[...node.entries.keys()].sort()];
        let idx = Number(cookie),
          used = 0;
        while(idx < names.length && used < bufLen) {
          const name = names[idx];
          const child = name === "." ? node : name === ".." ? node.parent || tree.root : node.entries.get(name);
          const nb = enc.encode(name);
          const entry = new Uint8Array(24 + nb.length);
          const ed = new DataView(entry.buffer);
          ed.setBigUint64(0, BigInt(idx + 1), true);
          ed.setBigUint64(8, BigInt(child ? child.ino : 0), true);
          ed.setUint32(16, nb.length, true);
          ed.setUint8(20, filetype(child));
          entry.set(nb, 24);
          const n = Math.min(entry.length, bufLen - used);
          m.set(entry.subarray(0, n), buf + used);
          used += n;
          idx++;
        }
        d.setUint32(bufusedPtr, used, true);
        return 0;
      },

      path_open(dirfd, dirflags, pathPtr, pathLen, oflags, rightsBase, rightsInh, fdflags, fdPtr) {
        const dir = dirNode(dirfd),
          p = str(pathPtr, pathLen);
        const node = openNode(tree, dir, p, !!(oflags & 1), !!(oflags & 4), !!(oflags & 8), !!(oflags & 2), !!(dirflags & 1));
        const fd = allocFd({ node, offset: 0, flags: fdflags & 0xffff });
        dv().setUint32(fdPtr, fd, true);
        return 0;
      },

      path_filestat_get(dirfd, flags, pathPtr, pathLen, ptr) {
        const node = resolve(tree, dirNode(dirfd), str(pathPtr, pathLen), !!(flags & 1));
        chk(u8(), ptr, 64);
        u8().fill(0, ptr, ptr + 64);
        writeFilestat(dv(), ptr, node, DEV_VFS);
        return 0;
      },

      path_filestat_set_times(dirfd, flags, pathPtr, pathLen, atim, mtim, fstFlags) {
        const n = resolve(tree, dirNode(dirfd), str(pathPtr, pathLen), !!(flags & 1));
        const now = nowNs();
        if(fstFlags & 1) n.atim = atim;
        if(fstFlags & 2) n.atim = now;
        if(fstFlags & 4) n.mtim = mtim;
        if(fstFlags & 8) n.mtim = now;
        n.ctim = now;
        REV++;
        return 0;
      },

      path_create_directory(dirfd, pathPtr, pathLen) {
        const { parent, name } = parentOf(tree, dirNode(dirfd), str(pathPtr, pathLen));
        if(parent.entries.has(name)) return E.EEXIST;
        parent.entries.set(name, mkDir(tree, parent));
        touch(parent);
        return 0;
      },

      path_remove_directory(dirfd, pathPtr, pathLen) {
        const { parent, name } = parentOf(tree, dirNode(dirfd), str(pathPtr, pathLen));
        const n = parent.entries.get(name);
        if(!n) return E.ENOENT;
        if(n.type !== "dir") return E.ENOTDIR;
        if(n.entries.size) return E.ENOTEMPTY;
        parent.entries.delete(name);
        touch(parent);
        return 0;
      },

      path_unlink_file(dirfd, pathPtr, pathLen) {
        const { parent, name } = parentOf(tree, dirNode(dirfd), str(pathPtr, pathLen));
        const n = parent.entries.get(name);
        if(!n) return E.ENOENT;
        if(n.type === "dir") return E.EISDIR;
        parent.entries.delete(name);
        touch(parent);
        return 0;
      },

      path_rename(oldFd, oldPtr, oldLen, newFd, newPtr, newLen) {
        renameNode(tree, dirNode(oldFd), str(oldPtr, oldLen), dirNode(newFd), str(newPtr, newLen));
        return 0;
      },

      path_symlink(oldPtr, oldLen, dirfd, newPtr, newLen) {
        const target = str(oldPtr, oldLen);
        const { parent, name } = parentOf(tree, dirNode(dirfd), str(newPtr, newLen));
        if(parent.entries.has(name)) return E.EEXIST;
        parent.entries.set(name, mkLink(tree, target));
        touch(parent);
        return 0;
      },

      path_readlink(dirfd, pathPtr, pathLen, buf, bufLen, bufusedPtr) {
        const n = resolve(tree, dirNode(dirfd), str(pathPtr, pathLen), false);
        if(n.type !== "symlink") return E.EINVAL;
        const m = u8();
        chk(m, buf, bufLen);
        const b = enc.encode(n.target),
          k = Math.min(b.length, bufLen);
        m.set(b.subarray(0, k), buf);
        dv().setUint32(bufusedPtr, k, true);
        return 0;
      },

      path_link() {
        return E.EPERM;
      },

      poll_oneoff(inPtr, outPtr, nsubs, neventsPtr) {
        const d = dv(),
          m = u8();
        chk(m, inPtr, nsubs * 48);
        const subs = [];
        for(let i = 0; i < nsubs; i++) {
          const p = inPtr + i * 48;
          const userdata = d.getBigUint64(p, true),
            tag = d.getUint8(p + 8);
          if(tag === 0) {
            const id = d.getUint32(p + 16, true);
            if(id > 3) return E.EINVAL;
            const timeout = d.getBigUint64(p + 24, true);
            const absolute = (d.getUint16(p + 40, true) & 1) !== 0;
            subs.push({ userdata, tag, id, deadline: absolute ? timeout : clockNs(id) + timeout });
          } else if(tag === 1 || tag === 2) {
            subs.push({ userdata, tag, fd: d.getUint32(p + 16, true) });
          } else return E.EINVAL;
        }
        const pipeWait = subs.some(s => s.tag === 1 && fds.get(s.fd) && fds.get(s.fd).pipe);
        for(;;) {
          /* read before the check: a ring rung in between changes the cell, so the wait below returns at once */
          const seen = bell ? Atomics.load(bell, 0) : 0;
          const ready = readyList(subs);
          if(ready.length) {
            chk(m, outPtr, ready.length * 32);
            let i = 0;
            for(const r of ready) {
              const p = outPtr + i * 32;
              m.fill(0, p, p + 32);
              d.setBigUint64(p, r.s.userdata, true);
              d.setUint16(p + 8, r.error, true);
              d.setUint8(p + 10, r.s.tag);
              d.setBigUint64(p + 16, r.nbytes, true);
              i++;
            }
            d.setUint32(neventsPtr, ready.length, true);
            return 0;
          }
          let ms = Infinity;
          for(const s of subs) {
            if(s.tag === 0) ms = Math.min(ms, Number(s.deadline - clockNs(s.id)) / 1e6);
          }
          const fd0 = isTty && subs.some(s => s.tag === 1 && s.fd === 0);
          if(pipeWait) {
            /* pipes, and the tty ring too when it was given the same bell */
            Atomics.wait(bell, 0, seen, ms === Infinity ? Infinity : Math.max(0, ms));
            if(isTty && tty.flag.peek()) {
              d.setUint32(neventsPtr, 0, true);
              return E.EINTR;
            }
          } else if(fd0) {
            tty.ready(ms === Infinity ? -1 : Math.max(0, ms));
            if(tty.flag.peek()) {
              d.setUint32(neventsPtr, 0, true);
              return E.EINTR;
            }
          } else if(ms !== Infinity) {
            const wait = Math.max(0, ms);
            const cut = input.sleep ? input.sleep(wait) : (sleepMs(wait), false);
            if(cut && isTty) {
              d.setUint32(neventsPtr, 0, true);
              return E.EINTR;
            }
          } else {
            /* nothing subscribed can ever become ready */
            d.setUint32(neventsPtr, 0, true);
            return E.ENOSYS;
          }
        }
      },
    };
    for(const k of Object.keys(wasi)) wasi[k] = guard(wasi[k]);

    const ttyApi = isTty
      ? {
          tcgetattr(fd, ptr) {
            if(fd < 0 || fd > 2) return E.ENOTTY;
            chk(u8(), ptr, 48);
            const d = dv();
            d.setUint32(ptr, tty.iflag >>> 0, true);
            d.setUint32(ptr + 4, tty.oflag >>> 0, true);
            d.setUint32(ptr + 8, tty.cflag >>> 0, true);
            d.setUint32(ptr + 12, tty.lflag >>> 0, true);
            u8().set(tty.cc, ptr + 16);
            return 0;
          },

          tcsetattr(fd, action, ptr) {
            if(fd < 0 || fd > 2) return E.ENOTTY;
            if(action !== 0 && action !== 1 && action !== 2) return E.EINVAL;
            chk(u8(), ptr, 48);
            const d = dv();
            tty.iflag = d.getUint32(ptr, true);
            tty.oflag = d.getUint32(ptr + 4, true);
            tty.cflag = d.getUint32(ptr + 8, true);
            tty.lflag = d.getUint32(ptr + 12, true);
            tty.cc.set(u8().subarray(ptr + 16, ptr + 48));
            if(action === 2) tty.flush(); /* FLUSH drops queued input */
            return 0;
          },

          interrupted() {
            return tty.flag.take() ? 1 : 0;
          },
        }
      : {
          tcgetattr() {
            return E.ENOTTY;
          },

          tcsetattr() {
            return E.ENOTTY;
          },

          interrupted() {
            return 0;
          },
        };

    const inst = { instance: null, exports: null, memory: null, wasi, tty: ttyApi, start, initialize, addPipe };
    /* o.signal: an abort is a Ctrl-C (the interrupt flag), for as long as start() runs */
    const onAbort = () => tty.flag.raise();
    function start() {
      const ex = inst.exports;
      /* headless and reactor modules have no _start: exit code 0 */
      if(!ex || typeof ex._start !== "function") return 0;
      if(o.signal) {
        if(o.signal.aborted) onAbort();
        else o.signal.addEventListener("abort", onAbort);
      }
      try {
        ex._start();
        return 0;
      } catch(e) {
        if(e instanceof ExitSignal) return e.code;
        throw e;
      } finally {
        if(o.signal) o.signal.removeEventListener("abort", onAbort);
        persist();
      }
    }

    function initialize() {
      const ex = inst.exports;
      if(ex && typeof ex._initialize === "function") {
        try {
          ex._initialize();
        } catch(e) {
          if(!(e instanceof ExitSignal)) throw e;
        }
      }
    }

    if(bytes === null || bytes === undefined) {
      memory = new WebAssembly.Memory({ initial: 2 });
    } else {
      const mod = bytes instanceof WebAssembly.Module ? bytes : await WebAssembly.compile(bytes);
      const groups = new Map();
      for(const im of WebAssembly.Module.imports(mod)) {
        if(!groups.has(im.module)) groups.set(im.module, new Set());
        groups.get(im.module).add(im.name);
      }
      const needed = groups.get("wasi_snapshot_preview1");
      if(needed) for(const n of needed) if (!wasi[n]) wasi[n] = () => E.ENOSYS;
      const imports = { wasi_snapshot_preview1: wasi, wasi_tty: ttyApi };
      for(const [name, names] of groups) {
        if(name === "wasi_snapshot_preview1" || name === "wasi_tty") continue;
        const g = o.extraImports && o.extraImports[name];
        if(!g) throw new Error('wasi-host: no import group supplied for "' + name + '" (' + [...names].join(", ") + ")");
        for(const n of names) {
          if(g[n] === undefined) throw new Error('wasi-host: missing import "' + name + "." + n + '"');
        }
        imports[name] = g;
      }
      inst.instance = await WebAssembly.instantiate(mod, imports);
      inst.exports = inst.instance.exports;
      memory = inst.exports.memory;
    }
    inst.memory = memory;
    return inst;
  }

  return {
    vfs,
    tty: {
      resize(rows, cols) {
        size.rows = rows;
        size.cols = cols;
        tty.reports.push(report(rows, cols));
      },

      interrupt() {
        tty.flag.raise();
      },
    },
    spawn,
  };
}
