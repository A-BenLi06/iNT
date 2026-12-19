// SPDX-License-Identifier: GPL-3.0-only
//! A private WSM kernel lives in the trustd worker. The launch owner
//! binds each inherited client pipe to its real application PID.
use super::{BUF, Client, Task, staging};
use crate::ipc::{Access, Kernel};
use crate::private::Pipe;
use std::os::windows::io::RawHandle;
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};

const NAME: &str = "com.apple.trustd";
const MAX: u32 = 65536;
const HEADER: u32 = 24;
const REQUEST: u32 = 0x40000000;
const REPLY: u32 = 0x20000000;
const SEND_INVALID_DEST: u32 = 0x10000003;

pub struct Route {
    task: Task,
    worker: bool,
    receive: u32,
    destination: u32,
    peer: u32,
    bounded_client: bool,
    callers: Option<[(u32, u32); 2]>,
}

impl Route {
    fn open(pipe: Pipe, worker: bool) -> Option<Self> {
        let vm = staging().ok()?;
        let (client, receive, destination) = if worker {
            let kernel = Arc::new(Kernel::default());
            let mut server = Client::local(kernel.clone());
            let port = server.check_in(NAME).ok()?;
            std::thread::Builder::new().spawn(move || pipe.serve(kernel)).ok()?;
            (server, port, 0)
        } else {
            let mut client = Client::private(pipe)?;
            let port = client.lookup(NAME).ok()?;
            let receive = client.allocate(1).ok()?;
            (client, receive, port)
        };
        Some(Self { task: Task(client, vm), worker, receive, destination, peer: 0,
                    bounded_client: false, callers: None })
    }

    fn shared(pipes: [(Pipe, u32); 2]) -> Option<Self> {
        let vm = staging().ok()?;
        let kernel = Arc::new(Kernel::default());
        kernel.manage(NAME.into());
        let mut server = Client::local_with_access(kernel.clone(), Access::Listener(NAME.into()));
        let receive = server.check_in(NAME).ok()?;
        let worker = u64::from(server.pid());
        let clients = Arc::new(AtomicUsize::new(pipes.len()));
        let mut callers = [(0, 0); 2];
        for ((pipe, pid), entry) in pipes.into_iter().zip(&mut callers) {
            let task = kernel.attach_worker(Access::Client(vec![NAME.into()].into()));
            *entry = (task.try_into().ok()?, pid);
            let service = kernel.clone();
            let clients = clients.clone();
            std::thread::Builder::new().spawn(move || {
                pipe.serve_task(&service, task);
                if clients.fetch_sub(1, Ordering::AcqRel) == 1 { service.detach(worker); }
            }).ok()?;
        }
        Some(Self { task: Task(server, vm), worker: true, receive, destination: 0, peer: 0,
                    bounded_client: false, callers: Some(callers) })
    }

    fn caller_pid(&self) -> Option<u32> {
        self.callers?.into_iter().find_map(|(task, pid)| (task == self.peer).then_some(pid))
    }

    fn exchange(&mut self, body: &[u8], result: &mut [u8]) -> Option<u32> {
        let Task(client, vm) = &mut self.task;
        // The server initially has only a receive right. Each accepted
        // request gives it a new send-once right for exactly one response.
        if self.destination != 0 {
            if body.is_empty() { return None; }
            let size = HEADER + body.len() as u32;
            let (bits, local, id) = if self.worker { (18, 0, REPLY) } else { (0x1513, self.receive, REQUEST) };
            for (i, word) in [bits, size, self.destination, local, 0, id].into_iter().enumerate() {
                if !vm.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()) { return None; }
            }
            if !vm.guest_write_bytes(BUF + 24, body) { return None; }
            let sent = client.mach_msg(vm, BUF, size, 0, 0, 0, 0x11, 0);
            // A disconnected shared client cannot consume its reply. Its
            // one-shot right is never used as another client's destination.
            if sent != 0 && !(self.callers.is_some() && sent == SEND_INVALID_DEST) { return None; }
            if self.worker { self.destination = 0; }
        } else if !self.worker || !body.is_empty() || self.peer != 0 {
            return None;
        }
        // The existing host deadline cancels a stuck worker. No timeout for
        // idle workers waiting for the next request, no polling on the UI thread.
        let (options, timeout) = if self.bounded_client { (0x102, 30_000) } else { (2, 0) };
        if client.mach_msg(vm, 0, 0, BUF, MAX + 8, self.receive, options, timeout) != 0 { return None; }
        let sender = client.last_sender();
        let (bits, id) = if self.worker { (0x1112, REQUEST) } else { (0x1200, REPLY) };
        let size = vm.read_u32(BUF + 4)?;
        let right = vm.read_u32(BUF + 8)?;
        let trusted_sender = if let Some(callers) = self.callers {
            callers.iter().any(|(task, _)| *task == sender)
        } else { self.peer == 0 || sender == self.peer };
        if sender == 0 || sender == client.pid() || !trusted_sender
            || vm.read_u32(BUF)? != bits || vm.read_u32(BUF + 12)? != self.receive
            || vm.read_u32(BUF + 20)? != id || (right != 0) != self.worker
            || size <= HEADER || size > MAX { return None; }
        self.peer = sender;
        if self.worker { self.destination = right; }
        let len = size - HEADER;
        vm.guest_read_bytes(BUF + 24, &mut result[..len as usize]).then_some(len)
    }
}

/// # Safety
/// Takes ownership of distinct valid pipe handles, including on failure.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_trust_open(input: RawHandle, output: RawHandle, worker: u32) -> *mut Route {
    let pipe = unsafe { Pipe::from_handles(input, output) };
    Route::open(pipe, worker != 0).map_or(std::ptr::null_mut(), |r| Box::into_raw(Box::new(r)))
}

/// # Safety
/// Owns four distinct valid pipe handles. The launch owner supplies the
/// actual PID paired with each pipe. The guest cannot set either PID.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_trust_open_shared(
    in_a: RawHandle, out_a: RawHandle, pid_a: u32, in_b: RawHandle, out_b: RawHandle, pid_b: u32,
) -> *mut Route {
    let a = unsafe { Pipe::from_handles(in_a, out_a) };
    let b = unsafe { Pipe::from_handles(in_b, out_b) };
    if pid_a <= 2 || pid_b <= 2 || pid_a == pid_b { return std::ptr::null_mut(); }
    Route::shared([(a, pid_a), (b, pid_b)]).map_or(std::ptr::null_mut(), |r| Box::into_raw(Box::new(r)))
}

/// # Safety
/// Takes ownership of two distinct valid pipe handles.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_trust_open_shared_client(input: RawHandle, output: RawHandle) -> *mut Route {
    let pipe = unsafe { Pipe::from_handles(input, output) };
    Route::open(pipe, false).map_or(std::ptr::null_mut(), |mut route| {
        route.bounded_client = true;
        Box::into_raw(Box::new(route))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn phase3_trust_caller_pid(route: &Route) -> u32 {
    route.caller_pid().unwrap_or(0)
}

/// # Safety
/// Exclusive route, len readable input bytes, MAX-HEADER writable output bytes
/// and three writable words for the local task, sending task and receive port.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_trust_exchange(route: &mut Route, data: *const u8, len: u32,
    result: *mut u8, info: *mut u32) -> u32 {
    if len > MAX - HEADER || (len != 0 && data.is_null()) || result.is_null() || info.is_null() { return 0; }
    let body = if len == 0 { &[] } else { unsafe { std::slice::from_raw_parts(data, len as usize) } };
    let out = unsafe { std::slice::from_raw_parts_mut(result, (MAX - HEADER) as usize) };
    let Some(size) = route.exchange(body, out) else { return 0 };
    unsafe { info.cast::<[u32; 3]>().write([route.task.0.pid(), route.peer, route.receive]); }
    size
}

/// # Safety
/// Close exactly once after the last exchange.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_trust_close(route: *mut Route) {
    drop(unsafe { Box::from_raw(route) });
}
