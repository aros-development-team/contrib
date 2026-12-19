// Copyright (C) 2026, The AROS Development Team. All rights reserved.

//! Console input with a timeout: AROS has no `poll()` or `select()` for
//! console streams, dos.library's `WaitForChar()` does the job.

use std::io;
use std::os::fd::RawFd;
use std::time::Duration;

extern "C" {
    fn aros_compat_wait_char(fd: libc::c_int, micros: libc::c_long) -> libc::c_int;
}

/// Waits until a read from the console behind `fd` would not block, for at
/// most `timeout` (`None`: for ever). Returns whether there is input.
pub fn wait_readable(fd: RawFd, timeout: Option<Duration>) -> io::Result<bool> {
    // WaitForChar() takes microseconds in a 32 bit value: wait in slices.
    const SLICE: Duration = Duration::from_secs(60);
    let mut left = timeout;

    loop {
        let slice = match left {
            Some(t) => t.min(SLICE),
            None => SLICE,
        };
        match unsafe { aros_compat_wait_char(fd, slice.as_micros() as libc::c_long) } {
            1 => return Ok(true),
            0 => {}
            _ => {
                return Err(io::Error::new(
                    io::ErrorKind::Unsupported,
                    "not a console stream",
                ))
            }
        }
        if let Some(t) = left.as_mut() {
            *t = t.saturating_sub(slice);
            if t.is_zero() {
                return Ok(false);
            }
        }
    }
}
