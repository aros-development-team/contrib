// Copyright (C) 2026, The AROS Development Team. All rights reserved.

//! What Radicle needs from a unix system that AROS provides differently.
//!
//! * [`process`]: `std::process` for AROS. Rust's own `Command` cannot start
//!   a program there (there is no `fork()`); this one goes through the C
//!   library's `vfork()` and `exec()`. On every other system the module is
//!   `std::process` itself, so code written against it needs no `cfg`.
//! * [`net`]: `UnixListener` and `UnixStream` for AROS, which has no local
//!   sockets: a TCP socket on the loopback interface, with the port number
//!   kept in the file the socket is named after.
//! * [`console`]: waiting for console input with a timeout.
//! * [`path`]: conversion between AmigaDOS paths and the unix paths of
//!   programs such as git; the identity on other systems.

#[cfg(target_os = "aros")]
#[path = "process.rs"]
mod aros_process;

/// `std::process`, with a `Command` that works on AROS.
pub mod process {
    #[cfg(target_os = "aros")]
    pub use crate::aros_process::*;
    #[cfg(not(target_os = "aros"))]
    pub use std::process::*;
}

pub mod path;

#[cfg(target_os = "aros")]
pub mod console;
#[cfg(target_os = "aros")]
pub mod net;
