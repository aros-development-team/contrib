// Copyright (C) 2026, The AROS Development Team. All rights reserved.

//! Local stream sockets for AROS, with the interface of
//! `std::os::unix::net`. AROS has no `AF_UNIX`: a listener is a TCP socket
//! bound to a free port of the loopback interface, and the file it is named
//! after holds that port number for the clients to read.

use std::fs;
use std::io::{self, Read, Write};
use std::net::{Ipv4Addr, Shutdown, SocketAddrV4, TcpListener, TcpStream};
use std::path::{Path, PathBuf};
use std::time::Duration;

/// How long a client waits for the listener named by a socket file.
const CONNECT_TIMEOUT: Duration = Duration::from_secs(5);

fn read_port(path: &Path) -> io::Result<u16> {
    let text = fs::read_to_string(path)?;
    text.trim().parse::<u16>().map_err(|_| {
        io::Error::new(
            io::ErrorKind::InvalidData,
            format!("{} is not a socket file", path.display()),
        )
    })
}

fn loopback(port: u16) -> std::net::SocketAddr {
    SocketAddrV4::new(Ipv4Addr::LOCALHOST, port).into()
}

/// Removes the socket file `path` once its listener is done with it.
/// AmigaDOS does not delete a file while it is open, and a client reading
/// the port number has it open for a moment: the removal is tried again
/// for a short while before the error is reported.
pub fn remove_socket_file<P: AsRef<Path>>(path: P) -> io::Result<()> {
    const ATTEMPTS: u32 = 50;
    const PAUSE: Duration = Duration::from_millis(20);
    let mut attempt = 0;

    loop {
        match fs::remove_file(path.as_ref()) {
            Err(e) if e.kind() == io::ErrorKind::ResourceBusy && attempt < ATTEMPTS => {
                attempt += 1;
                std::thread::sleep(PAUSE);
            }
            result => return result,
        }
    }
}

/// The address of a local socket: the path of its file, if it has one.
#[derive(Clone, Debug, Default)]
pub struct SocketAddr(Option<PathBuf>);

impl SocketAddr {
    pub fn as_pathname(&self) -> Option<&Path> {
        self.0.as_deref()
    }

    pub fn is_unnamed(&self) -> bool {
        self.0.is_none()
    }
}

/// A listening local socket.
#[derive(Debug)]
pub struct UnixListener {
    inner: TcpListener,
    path: PathBuf,
}

impl UnixListener {
    /// Listens on the socket file `path`. As with a unix socket, a file
    /// that is already there is an error (`AddrInUse`) whether or not
    /// anything still listens on it.
    pub fn bind<P: AsRef<Path>>(path: P) -> io::Result<Self> {
        let path = path.as_ref();

        if path.exists() {
            return Err(io::Error::new(
                io::ErrorKind::AddrInUse,
                format!("{} exists", path.display()),
            ));
        }

        let inner = TcpListener::bind(loopback(0))?;
        let port = inner.local_addr()?.port();

        // Written whole and renamed, so that no client reads half a number.
        let mut temp = path.as_os_str().to_owned();
        temp.push(".new");
        let temp = PathBuf::from(temp);
        fs::write(&temp, format!("{port}\n"))?;
        if let Err(e) = fs::rename(&temp, path) {
            let _ = fs::remove_file(&temp);
            return Err(e);
        }

        Ok(Self {
            inner,
            path: path.to_path_buf(),
        })
    }

    pub fn accept(&self) -> io::Result<(UnixStream, SocketAddr)> {
        let (stream, _) = self.inner.accept()?;
        Ok((UnixStream(stream), SocketAddr(None)))
    }

    pub fn incoming(&self) -> Incoming<'_> {
        Incoming(self)
    }

    pub fn local_addr(&self) -> io::Result<SocketAddr> {
        Ok(SocketAddr(Some(self.path.clone())))
    }

    pub fn set_nonblocking(&self, nonblocking: bool) -> io::Result<()> {
        self.inner.set_nonblocking(nonblocking)
    }

    pub fn try_clone(&self) -> io::Result<Self> {
        Ok(Self {
            inner: self.inner.try_clone()?,
            path: self.path.clone(),
        })
    }
}

/// The connections made to a [`UnixListener`].
#[derive(Debug)]
pub struct Incoming<'a>(&'a UnixListener);

impl Iterator for Incoming<'_> {
    type Item = io::Result<UnixStream>;

    /// Ends once the listening socket is gone for good (the program is
    /// ending and its sockets were closed under the thread that accepts): a
    /// unix process would not get to see that happen. The same errors also
    /// show briefly while another thread opens the network library, so
    /// they have to last before they count.
    fn next(&mut self) -> Option<Self::Item> {
        const ATTEMPTS: u32 = 100;
        const PAUSE: Duration = Duration::from_millis(20);
        let mut attempt = 0;

        loop {
            match self.0.accept() {
                Ok((stream, _)) => return Some(Ok(stream)),
                Err(e) if matches!(e.raw_os_error(), Some(libc::EBADF) | Some(libc::ENETDOWN)) => {
                    attempt += 1;
                    if attempt >= ATTEMPTS {
                        return None;
                    }
                    std::thread::sleep(PAUSE);
                }
                Err(e) => return Some(Err(e)),
            }
        }
    }
}

impl<'a> IntoIterator for &'a UnixListener {
    type Item = io::Result<UnixStream>;
    type IntoIter = Incoming<'a>;

    fn into_iter(self) -> Incoming<'a> {
        self.incoming()
    }
}

/// A connected local socket.
#[derive(Debug)]
pub struct UnixStream(TcpStream);

impl UnixStream {
    /// Connects to the listener of the socket file `path`. A missing file is
    /// `NotFound`; a file nothing listens on any more is `ConnectionRefused`.
    pub fn connect<P: AsRef<Path>>(path: P) -> io::Result<Self> {
        let port = read_port(path.as_ref())?;
        let stream = TcpStream::connect_timeout(&loopback(port), CONNECT_TIMEOUT).map_err(|e| {
            match e.kind() {
                io::ErrorKind::TimedOut | io::ErrorKind::WouldBlock => {
                    io::Error::new(io::ErrorKind::ConnectionRefused, e)
                }
                _ => e,
            }
        })?;
        let _ = stream.set_nodelay(true);

        Ok(Self(stream))
    }

    pub fn try_clone(&self) -> io::Result<Self> {
        self.0.try_clone().map(Self)
    }

    pub fn local_addr(&self) -> io::Result<SocketAddr> {
        Ok(SocketAddr(None))
    }

    pub fn peer_addr(&self) -> io::Result<SocketAddr> {
        Ok(SocketAddr(None))
    }

    pub fn set_read_timeout(&self, timeout: Option<Duration>) -> io::Result<()> {
        self.0.set_read_timeout(timeout)
    }

    pub fn set_write_timeout(&self, timeout: Option<Duration>) -> io::Result<()> {
        self.0.set_write_timeout(timeout)
    }

    pub fn read_timeout(&self) -> io::Result<Option<Duration>> {
        self.0.read_timeout()
    }

    pub fn write_timeout(&self) -> io::Result<Option<Duration>> {
        self.0.write_timeout()
    }

    pub fn set_nonblocking(&self, nonblocking: bool) -> io::Result<()> {
        self.0.set_nonblocking(nonblocking)
    }

    pub fn shutdown(&self, how: Shutdown) -> io::Result<()> {
        self.0.shutdown(how)
    }
}

impl Read for UnixStream {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        self.0.read(buf)
    }
}

impl Read for &UnixStream {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        (&self.0).read(buf)
    }
}

impl Write for UnixStream {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        self.0.write(buf)
    }

    fn flush(&mut self) -> io::Result<()> {
        self.0.flush()
    }
}

impl Write for &UnixStream {
    fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
        (&self.0).write(buf)
    }

    fn flush(&mut self) -> io::Result<()> {
        (&self.0).flush()
    }
}
