// SPDX-License-Identifier: GPL-3.0-only
//! A dedicated two-task WSM kernel lives in the trustd worker. Only the
//! app-side relay owns the other end of the two inherited pipes.
use super::{BUF, Client, Task, staging};
use crate::ipc::{Kernel, Reply, Request};
use crate::session::{read_frame, write_frame};
use std::fs::File;
use std::io;
use std::os::windows::io::{FromRawHandle, RawHandle};
use std::sync::Arc;

const NAME: &str = "com.apple.trustd";
const MAX: u32 = 65536;
const HEADER: u32 = 24;
const REQUEST: u32 = 0x40000000;
const REPLY: u32 = 0x20000000;

pub(crate) struct Pipe(File, File);
impl Pipe {
    pub(crate) fn call(&mut self, request: Request) -> io::Result<Reply> {
        write_frame(&mut self.1, &request)?;
        read_frame(&mut self.0)
    }

    fn serve(mut self, kernel: Arc<Kernel>) {
        let task = kernel.attach();
        while let Ok(request) = read_frame(&mut self.0) {
            if write_frame(&mut self.1, &kernel.dispatch(task, request)).is_err() {
                break;
            }
        }
        kernel.detach(task);
    }
}

pub struct Route {
    task: Task,
    worker: bool,
    receive: u32,
    destination: u32,
    peer: u32,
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
        Some(Self { task: Task(client, vm), worker, receive, destination, peer: 0 })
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
            if !vm.guest_write_bytes(BUF + 24, body)
                || client.mach_msg(vm, BUF, size, 0, 0, 0, 0x11, 0) != 0 { return None; }
            if self.worker { self.destination = 0; }
        } else if !self.worker || !body.is_empty() || self.peer != 0 {
            return None;
        }
        // The existing host deadline cancels a stuck worker. No timeout for
        // idle workers waiting for the next request, no polling on the UI thread.
        if client.mach_msg(vm, 0, 0, BUF, MAX + 8, self.receive, 2, 0) != 0 { return None; }
        let sender = client.last_sender();
        let (bits, id) = if self.worker { (0x1112, REQUEST) } else { (0x1200, REPLY) };
        let size = vm.read_u32(BUF + 4)?;
        let right = vm.read_u32(BUF + 8)?;
        if sender == 0 || sender == client.pid() || (self.peer != 0 && sender != self.peer)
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
    let pipe = unsafe { Pipe(File::from_raw_handle(input), File::from_raw_handle(output)) };
    Route::open(pipe, worker != 0).map_or(std::ptr::null_mut(), |r| Box::into_raw(Box::new(r)))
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
