// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 PKPal contributors
//! The relay's sockets and threads, plain blocking ones: one takes connections in, one reads UDP, and each player has one that reads and one
//! that writes. What comes in goes to the rules (hub.rs), which one lock guards; nothing waits on a socket while holding it.

use crate::hub::{Hub, Stats};
use crate::random::os_random;
use crate::wire::{MAX_FRAME, UDP_MAX};
use crate::Config;
use std::io::{ErrorKind, Read, Write};
use std::net::{IpAddr, Shutdown, SocketAddr, TcpListener, TcpStream, ToSocketAddrs, UdpSocket};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

/// The longest a thread waits before it looks around: for a stop, and for a time-out.
const WAIT: Duration = Duration::from_millis(500);
/// How soon a new connection is noticed. The standard library cannot wait for one and for a stop at the same time.
const ACCEPT_EVERY: Duration = Duration::from_millis(20);
/// How long one write may take before the player counts as gone.
const WRITE_TIME: Duration = Duration::from_secs(5);
const LINGER: Duration = Duration::from_millis(500);
/// For what a player who is leaving still has to be sent.
const FAREWELL: Duration = Duration::from_secs(1);
/// Two threads for each player, up to thousands of players: small stacks (the largest buffer on one is 16 KiB).
const STACK: usize = 128 * 1024;

/// What the launcher shows of its relay.
#[derive(Clone, serde::Serialize)]
pub struct Status {
    pub addr: String,
    pub udp: bool,
    pub clients: usize,
    pub stats: Stats,
}

/// A running relay; dropping it stops it.
pub struct RelayServer {
    addr: SocketAddr,
    udp: bool,
    hub: Arc<Mutex<Hub>>,
    stop: Arc<AtomicBool>,
    thread: Option<JoinHandle<()>>,
}

impl RelayServer {
    /// Listens on `addr` (TCP, and UDP on the same port unless the configuration says no) and serves on threads of its own. `stats_s`: a
    /// counters line in the log every so many seconds (0: never).
    pub fn start(addr: impl ToSocketAddrs, cfg: Config, stats_s: u64) -> std::io::Result<RelayServer> {
        let listener = TcpListener::bind(addr)?;
        listener.set_nonblocking(true)?;
        let addr = listener.local_addr()?;
        let udp = if cfg.udp { UdpSocket::bind(addr).and_then(|s| s.set_read_timeout(Some(WAIT)).map(|_| s)) } else { Err(ErrorKind::Unsupported.into()) };
        let mut run = [0u8; 8];
        os_random(&mut run)?;
        let name = format!("pkpal relay {} #{:016x}", env!("CARGO_PKG_VERSION"), u64::from_le_bytes(run));
        let wants_udp = cfg.udp;
        let mut hub = Hub::new(cfg, name);
        let udp = match udp.and_then(|s| Ok((s.try_clone()?, s))) {
            Ok((ours, hubs)) => {
                hub.set_udp(hubs);
                Some(ours)
            }
            Err(e) => {
                if wants_udp {
                    hub.log(&format!("UDP port {} cannot be opened ({}): everything goes over TCP", addr.port(), e));
                }
                None
            }
        };
        let hub = Arc::new(Mutex::new(hub));
        let stop = Arc::new(AtomicBool::new(false));
        let has_udp = udp.is_some();
        let shared = Arc::new(Shared { hub: hub.clone(), stop: stop.clone() });
        let every = Duration::from_secs(stats_s);
        let thread = std::thread::Builder::new().name("relay".into()).spawn(move || accept_loop(listener, udp, shared, every))?;
        Ok(RelayServer { addr, udp: has_udp, hub, stop, thread: Some(thread) })
    }

    pub fn local_addr(&self) -> SocketAddr {
        self.addr
    }

    pub fn status(&self) -> Status {
        let hub = self.hub.lock().unwrap();
        Status { addr: self.addr.to_string(), udp: self.udp, clients: hub.clients(), stats: hub.stats() }
    }

    /// Tells everyone in a room, closes every connection and waits for the threads.
    pub fn stop(&mut self) {
        self.stop.store(true, Ordering::Relaxed);
        if let Some(t) = self.thread.take() {
            let _ = t.join(); // a panic there has printed its message
        }
    }
}

impl Drop for RelayServer {
    fn drop(&mut self) {
        self.stop();
    }
}

/// What the threads share. `stop` is seen by every one of them within WAIT.
struct Shared {
    hub: Arc<Mutex<Hub>>,
    stop: Arc<AtomicBool>,
}

impl Shared {
    fn stopping(&self) -> bool {
        self.stop.load(Ordering::Relaxed)
    }
}

/// Nothing came within the wait, rather than a failure.
fn timed_out(e: &std::io::Error) -> bool {
    matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut | ErrorKind::Interrupted)
}

/// The relay's own thread: takes connections in, writes the counters line, and on a stop waits for every other thread.
fn accept_loop(listener: TcpListener, udp: Option<UdpSocket>, sh: Arc<Shared>, stats_every: Duration) {
    let mut threads: Vec<JoinHandle<()>> = Vec::new();
    if let Some(udp) = udp {
        let sh = sh.clone();
        threads.extend(spawn("relay-udp", move || udp_loop(&udp, &sh)));
    }
    let (mut next_prune, mut next_stats) = (Instant::now() + WAIT, Instant::now() + stats_every);
    while !sh.stopping() {
        match listener.accept() {
            Ok((sock, from)) => {
                let sh = sh.clone();
                // without a thread for it the connection is closed
                threads.extend(spawn("relay-client", move || serve(&Arc::new(sock), from, &sh)));
                continue;
            }
            // none waits, or there is no socket left for it: either way a little later
            Err(_) => std::thread::sleep(ACCEPT_EVERY),
        }
        let now = Instant::now();
        if now >= next_prune {
            next_prune = now + WAIT;
            threads.retain(|t| !t.is_finished());
            sh.hub.lock().unwrap().prune(now);
        }
        if !stats_every.is_zero() && now >= next_stats {
            next_stats = now + stats_every;
            let h = sh.hub.lock().unwrap();
            let s = h.stats();
            h.log(&format!(
                "{} connected, {} rooms with {} players; since the start: {} rooms, {} lists, {} refused, {} KiB over TCP, {} KiB over UDP",
                h.clients(),
                s.rooms,
                s.players,
                s.rooms_opened,
                s.lists,
                s.refused,
                s.tcp_bytes >> 10,
                s.udp_bytes >> 10
            ));
        }
    }
    sh.hub.lock().unwrap().shutdown();
    for t in threads {
        let _ = t.join(); // a panic there has printed its message
    }
}

fn spawn(name: &str, f: impl FnOnce() + Send + 'static) -> Option<JoinHandle<()>> {
    std::thread::Builder::new().name(name.into()).stack_size(STACK).spawn(f).ok()
}

/// Windows gives what became of one packet as the error of the next receive. The socket is in order after it: an earlier answer went to
/// a player who is gone (WSAECONNRESET), ran out of hops on its way (WSAENETRESET), or a packet was longer than the buffer (WSAEMSGSIZE).
fn about_one_packet(e: &std::io::Error) -> bool {
    const WSAEMSGSIZE: i32 = 10040;
    const WSAENETRESET: i32 = 10052;
    const WSAECONNRESET: i32 = 10054;
    cfg!(windows) && matches!(e.raw_os_error(), Some(WSAEMSGSIZE | WSAENETRESET | WSAECONNRESET))
}

fn udp_loop(udp: &UdpSocket, sh: &Shared) {
    let mut buf = [0u8; UDP_MAX + 1];
    while !sh.stopping() {
        match udp.recv_from(&mut buf) {
            Ok((n, SocketAddr::V4(from))) if n <= UDP_MAX => sh.hub.lock().unwrap().packet(&buf[..n], from, Instant::now()),
            Ok(_) => {}
            Err(e) if timed_out(&e) || about_one_packet(&e) => {}
            Err(_) => std::thread::sleep(ACCEPT_EVERY), // a failing socket must not spin
        }
    }
}

/// One connection, from its first byte to its last. This thread reads; a second one writes, so a slow player holds up nobody else.
fn serve(sock: &Arc<TcpStream>, from: SocketAddr, sh: &Arc<Shared>) {
    let IpAddr::V4(ip) = from.ip() else { return };
    let set = sock.set_nonblocking(false).and_then(|_| sock.set_nodelay(true)).and_then(|_| sock.set_read_timeout(Some(WAIT)));
    if set.and_then(|_| sock.set_write_timeout(Some(WRITE_TIME))).is_err() {
        return;
    }
    let admitted = {
        let mut h = sh.hub.lock().unwrap();
        h.admit(ip, Instant::now()).map(|id| (id, h.wake(id)))
    };
    let (id, wake) = match admitted {
        Ok(x) => x,
        Err(answer) if answer.is_empty() => return,
        Err(answer) => return say_goodbye(sock, &answer),
    };
    let writer = spawn("relay-write", {
        let (sock, sh) = (sock.clone(), sh.clone());
        move || write_loop(&sock, &sh, id, &wake)
    });
    let why = match &writer {
        Some(writer) => read_loop(sock, sh, id, writer),
        None => Some("no thread for it".into()),
    };
    let last = {
        let mut h = sh.hub.lock().unwrap();
        if let Some(why) = why {
            h.log(&format!("{} disconnected: {}", ip, why));
        }
        h.remove(id)
    };
    if let Some(w) = writer {
        // it ends now that the client is gone; what it was sending comes before `last`. One that takes its data a byte at a time
        // gets no more than this, or it would hold up the relay's stop
        let until = Instant::now() + FAREWELL;
        while !w.is_finished() && Instant::now() < until {
            std::thread::sleep(ACCEPT_EVERY);
        }
        if !w.is_finished() {
            let _ = sock.shutdown(Shutdown::Both);
        }
        let _ = w.join();
    }
    say_goodbye(sock, &last);
}

/// Reads what is there, after a wait of at most WAIT; an error that `timed_out` knows when nothing came.
#[cfg(not(windows))]
fn receive(mut sock: &TcpStream, buf: &mut [u8]) -> std::io::Result<usize> {
    sock.read(buf)
}

/// The same for Windows, where a connection is in doubt once a receive on it has timed out: it waits first, which does no harm, and
/// receives only when there is something.
#[cfg(windows)]
fn receive(mut sock: &TcpStream, buf: &mut [u8]) -> std::io::Result<usize> {
    use std::os::windows::io::{AsRawSocket, RawSocket};
    const POLLRDNORM: i16 = 0x0100;
    /// WSAPOLLFD
    #[repr(C)]
    struct PollFd {
        fd: RawSocket,
        events: i16,
        revents: i16,
    }
    #[link(name = "ws2_32")]
    extern "system" {
        fn WSAPoll(fds: *mut PollFd, count: u32, timeout_ms: i32) -> i32;
    }
    let mut fd = PollFd { fd: sock.as_raw_socket(), events: POLLRDNORM, revents: 0 };
    // SAFETY: one valid entry, and the count says one
    match unsafe { WSAPoll(&mut fd, 1, WAIT.as_millis() as i32) } {
        0 => Err(ErrorKind::TimedOut.into()),
        n if n < 0 => Err(std::io::Error::last_os_error()),
        _ => sock.read(buf), // data, the end of the connection or its error
    }
}

/// Reads frames until the connection is over. Some: the relay ends it, and why.
fn read_loop(sock: &TcpStream, sh: &Shared, id: u32, writer: &JoinHandle<()>) -> Option<String> {
    let mut input: Vec<u8> = Vec::new();
    let mut buf = [0u8; 16 * 1024];
    while !sh.stopping() {
        let n = match receive(sock, &mut buf) {
            Ok(0) => return None,
            Ok(n) => n,
            Err(e) if timed_out(&e) => {
                if writer.is_finished() {
                    return None; // its send failed; a wait on Windows need not notice that
                }
                0
            }
            Err(_) => return None,
        };
        input.extend_from_slice(&buf[..n]);
        let now = Instant::now();
        let mut h = sh.hub.lock().unwrap();
        let mut used = 0;
        while let Some(head) = input[used..].first_chunk::<4>() {
            let len = u32::from_le_bytes(*head) as usize;
            let end = used + 4 + len;
            let done = match input.get(used + 4..end) {
                _ if len == 0 || len > MAX_FRAME => h.frame(id, &[], now), // refused as malformed
                Some(f) => h.frame(id, f, now),
                None => break,
            };
            if let Err(why) = done {
                return Some(why);
            }
            used = end;
        }
        input.drain(..used);
        if let Some(why) = h.late(id, now) {
            return Some(why);
        }
    }
    None
}

fn write_loop(mut sock: &TcpStream, sh: &Shared, id: u32, wake: &Condvar) {
    let mut out = Vec::new();
    loop {
        let mut h = sh.hub.lock().unwrap();
        while h.drain(id, &mut out) && out.is_empty() {
            h = wake.wait(h).unwrap();
        }
        drop(h);
        if out.is_empty() {
            return;
        }
        if sock.write_all(&out).is_err() {
            let _ = sock.shutdown(Shutdown::Both); // the reader notices
            return;
        }
        out.clear();
    }
}

/// Sends the last bytes and gives the other side a moment to take them: closing with something of its unread could destroy them.
fn say_goodbye(mut sock: &TcpStream, last: &[u8]) {
    if sock.write_all(last).and_then(|_| sock.shutdown(Shutdown::Write)).is_err() {
        return;
    }
    let until = Instant::now() + LINGER;
    let mut buf = [0u8; 4096];
    while Instant::now() < until && sock.read(&mut buf).is_ok_and(|n| n > 0) {}
}
