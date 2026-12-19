# Radicle for AROS

[Radicle](https://radicle.dev/) is a peer-to-peer code collaboration stack
built on git. This port builds the heartwood release with the Rust crosstool
(`configure --enable-rust`) and installs three programs in `Developer/bin`,
next to git:

* `rad` - the command line tool,
* `radicle-node` - the node that seeds repositories and talks to peers,
* `git-remote-rad` - git's remote helper for `rad://` URLs.

Target `contrib-development-radicle` (part of `contrib-development` when the
tree is configured with Rust). git is required at run time and is built as a
dependency.

## Using it

Radicle keeps its keys, configuration and storage under `RAD_HOME`, or under
`.radicle` in `HOME`. AROS has no home directory, so one of the two has to be
set before the first `rad auth`:

    SetEnv SAVE RAD_HOME Work:Radicle

The node is started with `rad node start` and runs on as a background
process; `rad node stop` ends it. `Developer/bin` has to be in the shell's
command path: the programs start `git`, and git starts `git-remote-rad`.
git needs the TCP/IP stack running (it opens `bsdsocket.library` at start)
and the `Developer:` assign, which the Developer package makes.

Paths are AmigaDOS paths (`Work:Projects/x`). git itself names files the
unix way (`/Work/Projects/x`), which is what it prints; Radicle converts
where it hands a path to git or takes one from it.

## What is different on AROS

* **Child processes.** Rust's `std::process::Command` cannot start a program
  on AROS, and the C library's `vfork()` is not usable from a program with
  threads. `crates/aros-compat` has a `Command` with the interface of the
  standard one that creates the child through dos.library; the source uses
  it in place of `std::process`. A child cannot be killed: `Child::kill()`
  sends it a break and closes the pipes to it.
* **Local sockets.** There are no unix domain sockets. The node's control
  socket (`node/control.sock`) is a TCP socket on the loopback interface,
  and the socket file holds its port number (`aros_compat::net`). The
  TCP/IP stack has to be running, with its loopback interface, for `rad` to
  reach the node. There is no ssh-agent: the key's passphrase is asked for,
  or taken from `RAD_PASSPHRASE`.
* **Terminal.** `crossterm` has an AROS backend: raw mode through the C
  library's termios, key input from the console with a timeout
  (`aros_compat::console`), the window size from the console's window bounds
  report. The other terminal crates (`console`, `gix-prompt`) are adjusted
  to match.
  The console knows the eight basic colours only, so 256-colour and RGB
  colours are sent as the nearest basic one, and sequences it would print
  (bracketed paste, cursor visibility by DEC private mode) are left out or
  replaced. The console's character set is ISO-8859-1: the symbols Radicle
  prints in UTF-8 (check marks, box lines, arrows) show as accented
  characters.
* **Peer addresses.** A peer name with IPv4 and IPv6 addresses is dialled
  on its IPv4 address: the resolver lists the IPv6 one first also without
  an IPv6 route.
* **Signals.** `radicle-signals` handles `SIGINT` (a break), `SIGTERM` and
  `SIGHUP` with the C library's `sigaction()`; there is no `SIGWINCH`.
* **libgit2** (inside the programs) is built without `mmap()`, without its
  own network transports and without starting programs; its path functions
  know AmigaDOS volumes, and `.` and `..` components are rewritten for DOS.
  Every repository counts as owned by the user.
* **SQLite** is built without WAL and without memory mapped I/O, and locks
  a database with a lock directory beside it (the C library has no
  byte-range locks). A program that dies inside a transaction leaves that
  directory (`<database>.lock`) behind; remove it by hand.
* **Log file.** The node's log is `node/node.log.<n>`; `node/node.log` is a
  hard link to the newest one where the file system has hard links, and
  `rad node logs` reads the newest numbered file where it has not.

## Files

* `mmakefile.src` - fetches the heartwood release and the crates patched
  here, writes the cargo configuration, builds and installs.
* `heartwood-<version>-aros.diff` - the changes to Radicle itself.
* `<crate>-<version>-aros.diff` - the crates.io crates only Radicle needs
  changed (`libgit2-sys`, `sqlite3-src`, `tree-sitter`, `crossterm`,
  `console`, `gix-prompt`). The others (`libc`, `getrandom`, `mio`,
  `socket2`, `rustix`, ...) come from the shared crate stores, see
  `contrib/development/rust/README.md`.
* `crates/aros-compat` - child processes, local sockets, console waits and
  path conversion, written for this port.

## Not done

* Tested between two AROS nodes on one machine (connect, clone, fetch,
  issues, patches) and against a Linux node of the same release (connect,
  clone, an issue fetched in each direction). The public seed nodes have
  not been reached.
* `rad` commands that open an editor or a pager start the program named by
  `VISUAL`, `EDITOR` or `PAGER`; nothing is set up by default.
* Tor and I2P peers (through a SOCKS5 proxy) are untested.
