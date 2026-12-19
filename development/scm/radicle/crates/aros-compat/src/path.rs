// Copyright (C) 2026, The AROS Development Team. All rights reserved.

//! Paths for programs that use unix paths on AROS.
//!
//! A program built with the AROS C library's unix path handling, such as
//! git, names files `/Volume/drawer/file`; Rust programs name them the
//! AmigaDOS way, `Volume:drawer/file`. These convert a path that crosses
//! from one to the other: as an argument, in an environment variable or in
//! the output of such a program. On every other system they return the path
//! as it is.

use std::path::{Path, PathBuf};

/// The path as a program with unix paths names it.
#[cfg(target_os = "aros")]
pub fn to_unix<P: AsRef<Path>>(path: P) -> PathBuf {
    use std::ffi::OsString;
    use std::os::unix::ffi::{OsStrExt, OsStringExt};

    let bytes = path.as_ref().as_os_str().as_bytes();
    let volume = bytes
        .iter()
        .position(|b| *b == b':' || *b == b'/')
        .filter(|i| bytes[*i] == b':');

    match volume {
        Some(colon) => {
            let mut unix = Vec::with_capacity(bytes.len() + 2);
            unix.push(b'/');
            unix.extend_from_slice(&bytes[..colon]);
            if colon + 1 < bytes.len() {
                unix.push(b'/');
                unix.extend_from_slice(&bytes[colon + 1..]);
            }
            PathBuf::from(OsString::from_vec(unix))
        }
        None => path.as_ref().to_path_buf(),
    }
}

/// The AmigaDOS path of what a program with unix paths names `path`.
#[cfg(target_os = "aros")]
pub fn from_unix<P: AsRef<Path>>(path: P) -> PathBuf {
    use std::ffi::OsString;
    use std::os::unix::ffi::{OsStrExt, OsStringExt};

    let bytes = path.as_ref().as_os_str().as_bytes();
    if bytes.len() < 2 || bytes[0] != b'/' {
        return path.as_ref().to_path_buf();
    }

    let rest = &bytes[1..];
    let (volume, tail) = match rest.iter().position(|b| *b == b'/') {
        Some(slash) => (&rest[..slash], &rest[slash + 1..]),
        None => (rest, &rest[rest.len()..]),
    };
    let mut dos = Vec::with_capacity(bytes.len());
    dos.extend_from_slice(volume);
    dos.push(b':');
    dos.extend_from_slice(tail);
    PathBuf::from(OsString::from_vec(dos))
}

#[cfg(not(target_os = "aros"))]
pub fn to_unix<P: AsRef<Path>>(path: P) -> PathBuf {
    path.as_ref().to_path_buf()
}

#[cfg(not(target_os = "aros"))]
pub fn from_unix<P: AsRef<Path>>(path: P) -> PathBuf {
    path.as_ref().to_path_buf()
}
