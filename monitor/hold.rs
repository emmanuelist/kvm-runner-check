//! Holds one processor of the machine at a chosen instruction for a moment,
//! while the others run on. It is asked over a socket in the abstract
//! namespace, `vx-hold-<pid>`, one line a connection:
//!
//! - `arm <processor|any> <address in hex> <hold in us> <stops, 0 for no end>`
//! - `off`
//! - `read`: what was counted since the last `arm`

use std::cell::Cell;
use std::collections::BTreeSet;
use std::io::{BufRead, BufReader, Write};
use std::os::linux::net::SocketAddrExt;
use std::os::unix::net::{SocketAddr, UnixListener, UnixStream};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, Once};
use std::time::Duration;

use kvm_bindings::{KVM_GUESTDBG_ENABLE, KVM_GUESTDBG_USE_HW_BP, kvm_guest_debug};
use kvm_ioctls::VcpuFd;

use super::{kick_thread, lock};

/// RFLAGS.RF: the instruction is run once without its breakpoint.
const RESUME: u64 = 1 << 16;

#[derive(Clone, Copy)]
struct Order {
    processor: Option<usize>,
    at: u64,
    hold: Duration,
    left: Option<u64>,
}

struct State {
    order: Option<Order>,
    stops: u64,
    /// Stops at an instruction no order names any more.
    stray: u64,
    errors: u64,
    /// The address spaces (CR3) the stops were in.
    spaces: BTreeSet<u64>,
    threads: Vec<libc::pthread_t>,
}

static STATE: Mutex<State> = Mutex::new(State {
    order: None,
    stops: 0,
    stray: 0,
    errors: 0,
    spaces: BTreeSet::new(),
    threads: Vec::new(),
});
/// Raised with every change of the order; a processor takes it on before it
/// next runs.
static VERSION: AtomicU64 = AtomicU64::new(0);

thread_local! {
    static TAKEN: Cell<u64> = const { Cell::new(0) };
}

pub fn listen(threads: Vec<libc::pthread_t>) {
    static ONCE: Once = Once::new();
    lock(&STATE).threads = threads;
    ONCE.call_once(|| {
        let name = format!("vx-hold-{}", std::process::id());
        let bound = SocketAddr::from_abstract_name(name.as_bytes())
            .and_then(|address| UnixListener::bind_addr(&address));
        match bound {
            Ok(listener) => {
                let _ = std::thread::Builder::new()
                    .name("virtax-hold".into())
                    .spawn(move || {
                        for stream in listener.incoming().flatten() {
                            let _ = answer(stream);
                        }
                    });
            }
            Err(error) => tracing::warn!(%error, "no socket to hold processors by"),
        }
    });
}

fn answer(stream: UnixStream) -> std::io::Result<()> {
    let mut line = String::new();
    BufReader::new(&stream).read_line(&mut line)?;
    let said = obey(line.trim()).unwrap_or_else(|| "not understood".to_owned());
    writeln!(&stream, "{said}")
}

fn obey(line: &str) -> Option<String> {
    let words: Vec<&str> = line.split_whitespace().collect();
    match words.as_slice() {
        ["arm", processor, at, hold, stops] => {
            let order = Order {
                processor: match *processor {
                    "any" => None,
                    id => Some(id.parse().ok()?),
                },
                at: u64::from_str_radix(at.trim_start_matches("0x"), 16).ok()?,
                hold: Duration::from_micros(hold.parse().ok()?),
                left: Some(stops.parse().ok()?).filter(|stops| *stops > 0),
            };
            let mut state = lock(&STATE);
            state.order = Some(order);
            (state.stops, state.stray, state.errors) = (0, 0, 0);
            state.spaces.clear();
            changed(&state);
            Some("ok".to_owned())
        }
        ["off"] => {
            let mut state = lock(&STATE);
            state.order = None;
            changed(&state);
            Some("ok".to_owned())
        }
        ["read"] => {
            let state = lock(&STATE);
            Some(format!(
                "stops={} stray={} errors={} spaces={}",
                state.stops,
                state.stray,
                state.errors,
                state.spaces.len()
            ))
        }
        _ => None,
    }
}

fn changed(state: &State) {
    VERSION.fetch_add(1, Ordering::SeqCst);
    for thread in &state.threads {
        kick_thread(*thread);
    }
}

/// Takes on the newest order, before processor `id` runs.
pub fn before_run(id: usize, vcpu: &VcpuFd) {
    let version = VERSION.load(Ordering::SeqCst);
    if TAKEN.with(Cell::get) == version {
        return;
    }
    let mut state = lock(&STATE);
    let mut debug = kvm_guest_debug::default();
    if let Some(order) = state.order
        && order.processor.is_none_or(|its| its == id)
    {
        debug.control = KVM_GUESTDBG_ENABLE | KVM_GUESTDBG_USE_HW_BP;
        debug.arch.debugreg[0] = order.at;
        // Breakpoint 0, on execution.
        debug.arch.debugreg[7] = 0x402;
    }
    if vcpu.set_guest_debug(&debug).is_err() {
        state.errors += 1;
    }
    TAKEN.with(|taken| taken.set(version));
}

/// Processor `id` stopped at `at`: holds it there, then lets it go on.
pub fn stopped(vcpu: &VcpuFd, at: u64) {
    let space = vcpu.get_sregs().map(|special| special.cr3);
    let mut state = lock(&STATE);
    let hold = match state.order {
        Some(mut order) if order.at == at => {
            state.stops += 1;
            if let Ok(space) = space {
                state.spaces.insert(space & !0xfff);
            }
            order.left = order.left.map(|left| left - 1);
            let done = order.left == Some(0);
            state.order = (!done).then_some(order);
            if done {
                changed(&state);
            }
            order.hold
        }
        _ => {
            state.stray += 1;
            Duration::ZERO
        }
    };
    drop(state);
    std::thread::sleep(hold);
    let gone_on = vcpu.get_regs().and_then(|mut plain| {
        plain.rflags |= RESUME;
        vcpu.set_regs(&plain)
    });
    if gone_on.is_err() {
        lock(&STATE).errors += 1;
    }
}
