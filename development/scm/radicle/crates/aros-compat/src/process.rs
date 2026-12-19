// Copyright (C) 2026, The AROS Development Team. All rights reserved.

//! `std::process` for AROS: the same types and methods, with child
//! processes created through dos.library (`glue.c`).
//!
//! Every child has a thread of this program that starts it, keeps the
//! descriptors it uses open and waits for it; nothing of the C library's
//! state is shared with the child, so children can be started from any
//! thread.
//!
//! What differs from a unix system:
//!
//! * A child has the three standard streams it is given and nothing else of
//!   this program's descriptors.
//! * [`Child::kill`] sends the break signal a Ctrl-C in a shell sends, and
//!   closes the pipes this side still holds.
//! * A child also sees the environment variables of the system (`ENV:`)
//!   whatever is done to the `Command`'s environment; only the variables of
//!   the process itself are set from it.
//! * The program ends only after its children: a child that is to stay
//!   behind is started with [`Command::detached`], and nothing is known of
//!   it afterwards.

use std::cell::UnsafeCell;
use std::collections::BTreeMap;
use std::ffi::{c_char, c_int, c_long, CString, OsStr, OsString};
use std::fmt;
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::fd::{AsFd, AsRawFd, BorrowedFd, FromRawFd, IntoRawFd, OwnedFd, RawFd};
use std::os::unix::ffi::{OsStrExt, OsStringExt};
use std::path::{Path, PathBuf};
use std::ptr;
use std::sync::mpsc;
use std::sync::{Arc, Condvar, Mutex};
use std::thread;

pub use std::process::{abort, exit, id, ExitCode, Termination};

/// `struct aros_child` of glue.c.
#[repr(C)]
struct RawChild {
    file: *const c_char,
    args: *const c_char,
    arglen: i32,
    stack: u32,
    waiter: *mut libc::c_void,
    sigmask: u32,
    task: *mut libc::c_void,
    rc: i32,
    error: i32,
    started: i32,
    done: i32,
}

extern "C" {
    fn aros_compat_find_program(name: *const c_char, buf: *mut c_char, size: c_long) -> c_int;
    fn aros_compat_start(
        child: *mut RawChild,
        envp: *const *const c_char,
        cwd: *const c_char,
        fds: *const c_int,
    ) -> c_int;
    fn aros_compat_wait(child: *mut RawChild) -> c_long;
    fn aros_compat_break(child: *mut RawChild);
    fn aros_compat_start_detached(
        command: *const c_char,
        envp: *const *const c_char,
        cwd: *const c_char,
        fd_out: c_int,
        fd_err: c_int,
    ) -> c_int;
}

/// The null device.
const NIL: &str = "NIL:";

fn cstring(s: &OsStr) -> io::Result<CString> {
    CString::new(s.as_bytes())
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "nul byte in an argument"))
}

/// A pipe: (read end, write end).
fn pipe() -> io::Result<(OwnedFd, OwnedFd)> {
    let mut fds = [0 as c_int; 2];
    if unsafe { libc::pipe(fds.as_mut_ptr()) } < 0 {
        return Err(io::Error::last_os_error());
    }
    unsafe { Ok((OwnedFd::from_raw_fd(fds[0]), OwnedFd::from_raw_fd(fds[1]))) }
}

/// One argument on an AmigaDOS argument line: quoted, with the escapes the
/// C start-up code undoes.
fn quote(arg: &OsStr, line: &mut Vec<u8>) {
    line.push(b'"');
    for byte in arg.as_bytes() {
        match byte {
            b'\n' => line.extend_from_slice(b"*N"),
            b'"' | b'*' => {
                line.push(b'*');
                line.push(*byte);
            }
            _ => line.push(*byte),
        }
    }
    line.push(b'"');
}

enum StdioKind {
    Inherit,
    Null,
    Piped,
    Fd(OwnedFd),
}

/// What a child's standard stream is connected to.
pub struct Stdio(StdioKind);

impl Stdio {
    pub fn piped() -> Self {
        Self(StdioKind::Piped)
    }

    pub fn inherit() -> Self {
        Self(StdioKind::Inherit)
    }

    pub fn null() -> Self {
        Self(StdioKind::Null)
    }
}

impl fmt::Debug for Stdio {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self.0 {
            StdioKind::Inherit => "Stdio(inherit)",
            StdioKind::Null => "Stdio(null)",
            StdioKind::Piped => "Stdio(piped)",
            StdioKind::Fd(_) => "Stdio(fd)",
        })
    }
}

impl From<OwnedFd> for Stdio {
    fn from(fd: OwnedFd) -> Self {
        Self(StdioKind::Fd(fd))
    }
}

impl FromRawFd for Stdio {
    unsafe fn from_raw_fd(fd: RawFd) -> Self {
        Self(StdioKind::Fd(OwnedFd::from_raw_fd(fd)))
    }
}

impl From<io::Stdout> for Stdio {
    /// The process's own standard output.
    fn from(_: io::Stdout) -> Self {
        Self(StdioKind::Inherit)
    }
}

impl From<io::Stderr> for Stdio {
    /// The process's own standard error.
    fn from(_: io::Stderr) -> Self {
        Self(StdioKind::Inherit)
    }
}

impl From<File> for Stdio {
    fn from(file: File) -> Self {
        Self(StdioKind::Fd(file.into()))
    }
}

impl From<ChildStdin> for Stdio {
    fn from(pipe: ChildStdin) -> Self {
        Self(StdioKind::Fd(pipe.0.into()))
    }
}

impl From<ChildStdout> for Stdio {
    fn from(pipe: ChildStdout) -> Self {
        Self(StdioKind::Fd(pipe.0.into()))
    }
}

impl From<ChildStderr> for Stdio {
    fn from(pipe: ChildStderr) -> Self {
        Self(StdioKind::Fd(pipe.0.into()))
    }
}

/// One standard stream of a child being started: the descriptor the child
/// gets (`None`: this program's own) and this side's end of a pipe.
struct Stream {
    child: Option<OwnedFd>,
    parent: Option<File>,
}

impl Stream {
    /// `input`: the stream is the child's standard input.
    fn open(stdio: Option<&Stdio>, default: &StdioKind, input: bool) -> io::Result<Self> {
        let kind = stdio.map_or(default, |s| &s.0);

        match kind {
            StdioKind::Inherit => Ok(Self {
                child: None,
                parent: None,
            }),
            StdioKind::Null => {
                let file = if input {
                    File::open(NIL)?
                } else {
                    OpenOptions::new().write(true).open(NIL)?
                };
                Ok(Self {
                    child: Some(file.into()),
                    parent: None,
                })
            }
            StdioKind::Piped => {
                let (reader, writer) = pipe()?;
                let (child, parent) = if input {
                    (reader, writer)
                } else {
                    (writer, reader)
                };
                Ok(Self {
                    child: Some(child),
                    parent: Some(File::from(parent)),
                })
            }
            StdioKind::Fd(fd) => Ok(Self {
                child: Some(fd.try_clone()?),
                parent: None,
            }),
        }
    }

    /// The descriptor the child gets: its own, or this program's
    /// `inherited`.
    fn raw(&self, inherited: RawFd) -> c_int {
        self.child.as_ref().map_or(inherited, |fd| fd.as_raw_fd())
    }
}

/// What a child process is started with, moved to the thread that starts
/// it.
struct Launch {
    file: CString,
    args: CString,
    env: Vec<CString>,
    cwd: CString,
    stdin: Stream,
    stdout: Stream,
    stderr: Stream,
}

/// A program to start, as `std::process::Command`.
pub struct Command {
    program: OsString,
    args: Vec<OsString>,
    env_clear: bool,
    env: BTreeMap<OsString, Option<OsString>>,
    cwd: Option<PathBuf>,
    stdin: Option<Stdio>,
    stdout: Option<Stdio>,
    stderr: Option<Stdio>,
    detached: bool,
}

impl Command {
    pub fn new<S: AsRef<OsStr>>(program: S) -> Self {
        Self {
            program: program.as_ref().to_owned(),
            args: Vec::new(),
            env_clear: false,
            env: BTreeMap::new(),
            cwd: None,
            stdin: None,
            stdout: None,
            stderr: None,
            detached: false,
        }
    }

    /// The child is to outlive this program (a daemon): it is started
    /// through the shell with no standard input, and with its output and
    /// error going to the files given for them, or nowhere. The [`Child`]
    /// returned for it knows nothing of the process. AROS only.
    pub fn detached(&mut self) -> &mut Self {
        self.detached = true;
        self
    }

    pub fn arg<S: AsRef<OsStr>>(&mut self, arg: S) -> &mut Self {
        self.args.push(arg.as_ref().to_owned());
        self
    }

    pub fn args<I, S>(&mut self, args: I) -> &mut Self
    where
        I: IntoIterator<Item = S>,
        S: AsRef<OsStr>,
    {
        for arg in args {
            self.arg(arg);
        }
        self
    }

    pub fn env<K, V>(&mut self, key: K, val: V) -> &mut Self
    where
        K: AsRef<OsStr>,
        V: AsRef<OsStr>,
    {
        self.env
            .insert(key.as_ref().to_owned(), Some(val.as_ref().to_owned()));
        self
    }

    pub fn envs<I, K, V>(&mut self, vars: I) -> &mut Self
    where
        I: IntoIterator<Item = (K, V)>,
        K: AsRef<OsStr>,
        V: AsRef<OsStr>,
    {
        for (key, val) in vars {
            self.env(key, val);
        }
        self
    }

    pub fn env_remove<K: AsRef<OsStr>>(&mut self, key: K) -> &mut Self {
        if self.env_clear {
            self.env.remove(key.as_ref());
        } else {
            self.env.insert(key.as_ref().to_owned(), None);
        }
        self
    }

    pub fn env_clear(&mut self) -> &mut Self {
        self.env_clear = true;
        self.env.clear();
        self
    }

    pub fn current_dir<P: AsRef<Path>>(&mut self, dir: P) -> &mut Self {
        self.cwd = Some(dir.as_ref().to_path_buf());
        self
    }

    pub fn stdin<T: Into<Stdio>>(&mut self, cfg: T) -> &mut Self {
        self.stdin = Some(cfg.into());
        self
    }

    pub fn stdout<T: Into<Stdio>>(&mut self, cfg: T) -> &mut Self {
        self.stdout = Some(cfg.into());
        self
    }

    pub fn stderr<T: Into<Stdio>>(&mut self, cfg: T) -> &mut Self {
        self.stderr = Some(cfg.into());
        self
    }

    pub fn get_program(&self) -> &OsStr {
        &self.program
    }

    pub fn get_args(&self) -> impl Iterator<Item = &OsStr> + '_ {
        self.args.iter().map(OsString::as_os_str)
    }

    pub fn get_envs(&self) -> impl Iterator<Item = (&OsStr, Option<&OsStr>)> + '_ {
        self.env.iter().map(|(k, v)| (k.as_os_str(), v.as_deref()))
    }

    pub fn get_current_dir(&self) -> Option<&Path> {
        self.cwd.as_deref()
    }

    /// The child's environment as `KEY=value` strings.
    fn environment(&self) -> io::Result<Vec<CString>> {
        let mut vars: BTreeMap<OsString, OsString> = if self.env_clear {
            BTreeMap::new()
        } else {
            std::env::vars_os().collect()
        };
        for (key, val) in &self.env {
            match val {
                Some(val) => {
                    vars.insert(key.clone(), val.clone());
                }
                None => {
                    vars.remove(key);
                }
            }
        }

        vars.into_iter()
            .map(|(key, val)| {
                let mut entry = key.into_vec();
                entry.push(b'=');
                entry.extend_from_slice(val.as_bytes());
                cstring(OsStr::from_bytes(&entry))
            })
            .collect()
    }

    fn spawn_with(&mut self, default: StdioKind, default_stdin: StdioKind) -> io::Result<Child> {
        let name = cstring(&self.program)?;
        let mut path = vec![0u8; 1024];
        let found = unsafe {
            aros_compat_find_program(
                name.as_ptr(),
                path.as_mut_ptr() as *mut c_char,
                path.len() as c_long,
            )
        };
        if found != 0 {
            return Err(io::Error::new(
                io::ErrorKind::NotFound,
                format!("program not found: {}", self.program.to_string_lossy()),
            ));
        }
        let end = path.iter().position(|b| *b == 0).unwrap_or(path.len());
        path.truncate(end);

        let mut line = Vec::new();
        if self.detached {
            // A shell command line: the program first.
            quote(OsStr::from_bytes(&path), &mut line);
        }
        for arg in &self.args {
            if !line.is_empty() {
                line.push(b' ');
            }
            quote(arg, &mut line);
        }
        if !self.detached {
            line.push(b'\n');
        }

        let cwd = match &self.cwd {
            Some(dir) => dir.clone(),
            None => std::env::current_dir()?,
        };

        let launch = Launch {
            file: cstring(OsStr::from_bytes(&path))?,
            args: cstring(OsStr::from_bytes(&line))?,
            env: self.environment()?,
            cwd: cstring(cwd.as_os_str())?,
            stdin: Stream::open(self.stdin.as_ref(), &default_stdin, true)?,
            stdout: Stream::open(self.stdout.as_ref(), &default, false)?,
            stderr: Stream::open(self.stderr.as_ref(), &default, false)?,
        };

        if self.detached {
            Child::start_detached(launch)
        } else {
            Child::start(launch)
        }
    }

    pub fn spawn(&mut self) -> io::Result<Child> {
        self.spawn_with(StdioKind::Inherit, StdioKind::Inherit)
    }

    pub fn output(&mut self) -> io::Result<Output> {
        self.spawn_with(StdioKind::Piped, StdioKind::Null)?
            .wait_with_output()
    }

    pub fn status(&mut self) -> io::Result<ExitStatus> {
        self.spawn_with(StdioKind::Inherit, StdioKind::Inherit)?
            .wait()
    }
}

impl fmt::Debug for Command {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:?}", self.program)?;
        for arg in &self.args {
            write!(f, " {arg:?}")?;
        }
        Ok(())
    }
}

/// How a child ended: the return code of the program.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ExitStatus(i32);

impl ExitStatus {
    pub fn success(&self) -> bool {
        self.0 == 0
    }

    pub fn code(&self) -> Option<i32> {
        Some(self.0)
    }

    /// AROS programs are not ended by signals.
    pub fn signal(&self) -> Option<i32> {
        None
    }

    pub fn exit_ok(&self) -> Result<(), ExitStatusError> {
        if self.success() {
            Ok(())
        } else {
            Err(ExitStatusError(*self))
        }
    }
}

impl fmt::Display for ExitStatus {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "exit status: {}", self.0)
    }
}

/// An unsuccessful [`ExitStatus`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ExitStatusError(ExitStatus);

impl ExitStatusError {
    pub fn code(&self) -> Option<i32> {
        self.0.code()
    }
}

impl fmt::Display for ExitStatusError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "process exited unsuccessfully: {}", self.0)
    }
}

impl std::error::Error for ExitStatusError {}

/// What a finished child wrote, and how it ended.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Output {
    pub status: ExitStatus,
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
}

macro_rules! pipe_end {
    ($name:ident) => {
        #[derive(Debug)]
        pub struct $name(File);

        impl AsRawFd for $name {
            fn as_raw_fd(&self) -> RawFd {
                self.0.as_raw_fd()
            }
        }

        impl AsFd for $name {
            fn as_fd(&self) -> BorrowedFd<'_> {
                self.0.as_fd()
            }
        }

        impl IntoRawFd for $name {
            fn into_raw_fd(self) -> RawFd {
                self.0.into_raw_fd()
            }
        }

        impl From<$name> for OwnedFd {
            fn from(pipe: $name) -> OwnedFd {
                pipe.0.into()
            }
        }
    };
}

pipe_end!(ChildStdin);
pipe_end!(ChildStdout);
pipe_end!(ChildStderr);

impl Write for ChildStdin {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.0.write(buf)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.0.flush()
    }
}

impl Write for &ChildStdin {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        (&self.0).write(buf)
    }

    fn flush(&mut self) -> io::Result<()> {
        (&self.0).flush()
    }
}

impl Read for ChildStdout {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        self.0.read(buf)
    }
}

impl Read for ChildStderr {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        self.0.read(buf)
    }
}

/// The state of a child, shared by its [`Child`] and the thread that waits
/// for it.
struct Shared {
    raw: UnsafeCell<RawChild>,
    status: Mutex<Option<ExitStatus>>,
    ended: Condvar,
}

// SAFETY: `raw` is written by the starting thread and by the child process
// as glue.c lays out, and otherwise only handed to aros_compat_break().
unsafe impl Send for Shared {}
unsafe impl Sync for Shared {}

/// A running or finished child process.
pub struct Child {
    /// `None` for a detached child.
    shared: Option<Arc<Shared>>,
    pub stdin: Option<ChildStdin>,
    pub stdout: Option<ChildStdout>,
    pub stderr: Option<ChildStderr>,
}

impl fmt::Debug for Child {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("Child").field("id", &self.id()).finish()
    }
}

impl Child {
    /// Starts the child on a thread of its own, which then waits for it.
    fn start(launch: Launch) -> io::Result<Self> {
        let Launch {
            file,
            args,
            env,
            cwd,
            mut stdin,
            mut stdout,
            mut stderr,
        } = launch;
        let parent_in = stdin.parent.take();
        let parent_out = stdout.parent.take();
        let parent_err = stderr.parent.take();

        let shared = Arc::new(Shared {
            raw: UnsafeCell::new(RawChild {
                file: ptr::null(),
                args: ptr::null(),
                arglen: 0,
                stack: 0,
                waiter: ptr::null_mut(),
                sigmask: 0,
                task: ptr::null_mut(),
                rc: 0,
                error: 0,
                started: 0,
                done: 0,
            }),
            status: Mutex::new(None),
            ended: Condvar::new(),
        });

        let (started, result) = mpsc::channel::<c_int>();
        let waiter = Arc::clone(&shared);
        thread::Builder::new()
            .name("child".to_owned())
            .spawn(move || {
                let raw = waiter.raw.get();
                let mut envp: Vec<*const c_char> = env.iter().map(|v| v.as_ptr()).collect();
                envp.push(ptr::null());
                let fds = [stdin.raw(0), stdout.raw(1), stderr.raw(2)];

                let error = unsafe {
                    (*raw).file = file.as_ptr();
                    (*raw).args = args.as_ptr();
                    (*raw).arglen = args.as_bytes().len() as i32;
                    aros_compat_start(raw, envp.as_ptr(), cwd.as_ptr(), fds.as_ptr())
                };
                let _ = started.send(error);
                if error != 0 {
                    return;
                }

                let rc = unsafe { aros_compat_wait(raw) };
                // The child's ends of its pipes: a reader of the other end
                // sees the end of the output now.
                drop((stdin, stdout, stderr));

                *waiter.status.lock().unwrap_or_else(|e| e.into_inner()) =
                    Some(ExitStatus(rc as i32));
                waiter.ended.notify_all();
            })?;

        match result.recv() {
            Ok(0) => Ok(Self {
                shared: Some(shared),
                stdin: parent_in.map(ChildStdin),
                stdout: parent_out.map(ChildStdout),
                stderr: parent_err.map(ChildStderr),
            }),
            Ok(error) => Err(io::Error::from_raw_os_error(error)),
            Err(_) => Err(io::Error::other("the child could not be started")),
        }
    }

    /// Starts a child that outlives this program.
    fn start_detached(launch: Launch) -> io::Result<Self> {
        let starter = thread::Builder::new()
            .name("child".to_owned())
            .spawn(move || {
                let mut envp: Vec<*const c_char> =
                    launch.env.iter().map(|v| v.as_ptr()).collect();
                envp.push(ptr::null());

                unsafe {
                    aros_compat_start_detached(
                        launch.args.as_ptr(),
                        envp.as_ptr(),
                        launch.cwd.as_ptr(),
                        launch.stdout.raw(-1),
                        launch.stderr.raw(-1),
                    )
                }
            })?;

        match starter.join() {
            Ok(0) => Ok(Self {
                shared: None,
                stdin: None,
                stdout: None,
                stderr: None,
            }),
            Ok(error) => Err(io::Error::from_raw_os_error(error)),
            Err(_) => Err(io::Error::other("the child could not be started")),
        }
    }

    /// The address of the child's control structure: unique among the
    /// children of this program. 0 for a detached child.
    pub fn id(&self) -> u32 {
        self.shared
            .as_ref()
            .map_or(0, |shared| shared.raw.get() as usize as u32)
    }

    fn is_detached() -> io::Error {
        io::Error::new(
            io::ErrorKind::Unsupported,
            "a detached child cannot be waited for",
        )
    }

    /// Waits for the child to end. Its standard input is closed first.
    pub fn wait(&mut self) -> io::Result<ExitStatus> {
        drop(self.stdin.take());

        let shared = self.shared.as_ref().ok_or_else(Self::is_detached)?;
        let mut status = shared.status.lock().unwrap_or_else(|e| e.into_inner());
        loop {
            if let Some(status) = *status {
                return Ok(status);
            }
            status = shared
                .ended
                .wait(status)
                .unwrap_or_else(|e| e.into_inner());
        }
    }

    pub fn try_wait(&mut self) -> io::Result<Option<ExitStatus>> {
        let shared = self.shared.as_ref().ok_or_else(Self::is_detached)?;
        let status = *shared.status.lock().unwrap_or_else(|e| e.into_inner());
        Ok(status)
    }

    /// Sends the child a break, as a Ctrl-C in its shell would, and closes
    /// the pipes to it that are still held here. A program that ignores
    /// both keeps running.
    pub fn kill(&mut self) -> io::Result<()> {
        let shared = self.shared.as_ref().ok_or_else(Self::is_detached)?;
        let running = shared
            .status
            .lock()
            .unwrap_or_else(|e| e.into_inner())
            .is_none();
        if running {
            unsafe { aros_compat_break(shared.raw.get()) };
            drop(self.stdin.take());
            drop(self.stdout.take());
            drop(self.stderr.take());
        }
        Ok(())
    }

    pub fn wait_with_output(mut self) -> io::Result<Output> {
        drop(self.stdin.take());

        let mut stdout = Vec::new();
        let mut stderr = Vec::new();

        match (self.stdout.take(), self.stderr.take()) {
            (None, None) => {}
            (Some(mut out), None) => {
                out.read_to_end(&mut stdout)?;
            }
            (None, Some(mut err)) => {
                err.read_to_end(&mut stderr)?;
            }
            (Some(mut out), Some(mut err)) => {
                // Both at once, or the child blocks on the pipe not read.
                thread::scope(|scope| -> io::Result<()> {
                    let reader = scope.spawn(move || -> io::Result<Vec<u8>> {
                        let mut buf = Vec::new();
                        err.read_to_end(&mut buf)?;
                        Ok(buf)
                    });
                    let result = out.read_to_end(&mut stdout);
                    stderr = reader
                        .join()
                        .map_err(|_| io::Error::other("the reader thread failed"))??;
                    result.map(|_| ())
                })?;
            }
        }

        let status = self.wait()?;
        Ok(Output {
            status,
            stdout,
            stderr,
        })
    }
}
