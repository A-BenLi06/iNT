//! Mach IPC boundary. Only task-local names and descriptors cross the wire.
//! The same kernel serves standalone library users and sessiond workers.
mod kernel;
mod message;
use crate::{session::Connection, shared::SharedMapping, vm::VmSpace};
pub(crate) use kernel::Kernel;
use serde::{Deserialize, Serialize};
use std::sync::Arc;

type Kr<T> = Result<T, u32>;
const INVALID_NAME: u32 = 15;
const INVALID_RIGHT: u32 = 17;
const INVALID_VALUE: u32 = 18;
const SEND_INVALID_RIGHT: u32 = 0x1000000a;
const SEND_INVALID_MEMORY: u32 = 0x1000000c;
const RCV_INVALID_DATA: u32 = 0x10004008;
const LIMIT: usize = 64 * 1024;

#[derive(Serialize, Deserialize)]
pub(crate) enum Request {
    Pid,
    SelfPort(u32),
    Stats,
    Allocate(u32),
    Modify(u32, u32, i32),
    Deallocate(u32),
    Destroy(u32),
    Insert(u32, u32, u32),
    Member(u32, u32, i32),
    Type(u32),
    Refs(u32, u32),
    Status(u32),
    IsSemaphore(u32),
    Limit(u32, u32),
    Notify(u32, u32, u32, bool),
    Publish(String, u32),
    Lookup(String),
    CreateSemaphore(i32, i32),
    DestroySemaphore(u32),
    Semaphore(i32, [u32; 4]),
    Send(Packet, Option<u32>),
    Receive(u32, u32, Option<u32>, bool),
    FinishReceive(bool),
}
#[derive(Serialize, Deserialize, Default)]
pub(crate) struct Packet {
    bytes: Vec<u8>,
    mappings: Vec<String>,
}

#[derive(Serialize, Deserialize, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    pub tasks: usize,
    pub ports: usize,
    pub messages: usize,
    pub mappings: usize,
    pub waiters: usize,
}
#[derive(Serialize, Deserialize)]
pub(crate) enum Reply {
    Value(Kr<u32>),
    Stats(Stats),
    Status([u32; 10]),
    Message(Packet),
    TooLarge(u32),
}

enum Service {
    Local(Arc<Kernel>, u64),
    Remote(Connection),
}
pub struct Client {
    service: Service,
    pid: u32,
}
impl Drop for Client {
    fn drop(&mut self) {
        if let Service::Local(k, task) = &self.service {
            k.detach(*task)
        }
    }
}
impl Default for Client {
    fn default() -> Self {
        Self::local(Arc::new(Kernel::default()))
    }
}
impl Client {
    fn local(k: Arc<Kernel>) -> Self {
        let task = k.attach();
        Self {
            service: Service::Local(k, task),
            pid: task as u32,
        }
    }
    pub fn from_env() -> Result<Self, String> {
        match Connection::from_env()? {
            Some(c) => Self::connect(c),
            None => Ok(Self::default()),
        }
    }
    pub fn connect(mut c: Connection) -> Result<Self, String> {
        let Reply::Value(Ok(pid)) = c.call(Request::Pid)? else {
            return Err("missing session task identity".into());
        };
        Ok(Self {
            service: Service::Remote(c),
            pid,
        })
    }
    pub fn pid(&self) -> u32 {
        self.pid
    }
    pub fn self_port(&mut self, name: u32) -> Kr<u32> {
        self.value(Request::SelfPort(name))
    }
    pub fn is_semaphore(&mut self, name: u32) -> bool {
        self.value(Request::IsSemaphore(name)) == Ok(1)
    }
    pub fn set_qlimit(&mut self, name: u32, limit: u32) -> u32 {
        self.code(Request::Limit(name, limit))
    }
    fn call(&mut self, req: Request) -> Reply {
        match &mut self.service {
            Service::Local(k, task) => k.dispatch(*task, req),
            Service::Remote(c) => c.call(req).unwrap_or(Reply::Value(Err(0x10000003))),
        }
    }
    fn value(&mut self, req: Request) -> Kr<u32> {
        match self.call(req) {
            Reply::Value(v) => v,
            _ => Err(5),
        }
    }
    fn code(&mut self, req: Request) -> u32 {
        self.value(req).unwrap_or_else(|e| e)
    }
    pub fn stats(&mut self) -> Kr<Stats> {
        match self.call(Request::Stats) {
            Reply::Stats(s) => Ok(s),
            _ => Err(5),
        }
    }
    pub fn allocate(&mut self, right: u32) -> Kr<u32> {
        self.value(Request::Allocate(right))
    }
    pub fn modify(&mut self, name: u32, right: u32, delta: i32) -> u32 {
        self.code(Request::Modify(name, right, delta))
    }
    pub fn deallocate(&mut self, name: u32) -> u32 {
        self.code(Request::Deallocate(name))
    }
    pub fn destroy(&mut self, name: u32) -> u32 {
        self.code(Request::Destroy(name))
    }
    pub fn insert(&mut self, name: u32, source: u32, disposition: u32) -> u32 {
        self.code(Request::Insert(name, source, disposition))
    }
    pub fn member(&mut self, port: u32, set: u32, trap: i32) -> u32 {
        self.code(Request::Member(port, set, trap))
    }
    pub fn port_type(&mut self, name: u32) -> Kr<u32> {
        self.value(Request::Type(name))
    }
    pub fn refs(&mut self, name: u32, right: u32) -> Kr<u32> {
        self.value(Request::Refs(name, right))
    }
    pub fn status(&mut self, name: u32) -> Kr<[u32; 10]> {
        match self.call(Request::Status(name)) {
            Reply::Status(s) => Ok(s),
            Reply::Value(Err(e)) => Err(e),
            _ => Err(5),
        }
    }
    pub fn request_dead_name(&mut self, name: u32, notify: u32, disposition: u32) -> Kr<u32> {
        self.notify_dead_name(name, notify, disposition, true)
    }
    pub(crate) fn notify_dead_name(
        &mut self,
        name: u32,
        notify: u32,
        disposition: u32,
        immediate: bool,
    ) -> Kr<u32> {
        self.value(Request::Notify(name, notify, disposition, immediate))
    }
    /// Initial rendezvous for trusted workers before a guest bootstrap server exists.
    pub fn publish(&mut self, key: &str, port: u32) -> u32 {
        self.code(Request::Publish(key.into(), port))
    }
    pub fn lookup(&mut self, key: &str) -> Kr<u32> {
        self.value(Request::Lookup(key.into()))
    }
    pub fn semaphore_create(&mut self, policy: i32, value: i32) -> Kr<u32> {
        self.value(Request::CreateSemaphore(policy, value))
    }
    pub fn semaphore_destroy(&mut self, name: u32) -> u32 {
        self.code(Request::DestroySemaphore(name))
    }
    pub fn semaphore(&mut self, trap: i32, args: &[u64]) -> u32 {
        self.code(Request::Semaphore(
            trap,
            std::array::from_fn(|i| args.get(i).copied().unwrap_or(0) as u32),
        ))
    }

    #[allow(clippy::too_many_arguments)]
    pub fn mach_msg(
        &mut self,
        vm: &mut VmSpace,
        send: u64,
        send_size: u32,
        recv: u64,
        recv_size: u32,
        recv_name: u32,
        options: u64,
        timeout_ms: u32,
    ) -> u32 {
        if options & 3 == 0 {
            return 0x10000013;
        }
        if options & 1 != 0 {
            let timeout = (options & 0x10 != 0).then_some(timeout_ms);
            if let Err(e) = self.send(vm, send, send_size as usize, timeout) {
                return e;
            }
        }
        if options & 2 != 0 {
            let timeout = (options & 0x100 != 0).then_some(timeout_ms);
            match self.call(Request::Receive(
                recv_name,
                recv_size,
                timeout,
                options & 4 != 0,
            )) {
                Reply::Message(packet) => {
                    let result = message::copy_out(vm, recv, packet);
                    let ack = self.code(Request::FinishReceive(result.is_ok()));
                    return result.err().unwrap_or(ack);
                }
                Reply::TooLarge(size) => {
                    if recv_size >= 8
                        && !recv
                            .checked_add(4)
                            .is_some_and(|p| vm.guest_write_bytes(p, &size.to_le_bytes()))
                    {
                        return RCV_INVALID_DATA;
                    }
                    return 0x10004004;
                }
                Reply::Value(Err(e)) => return e,
                _ => return RCV_INVALID_DATA,
            }
        }
        0
    }

    fn send(&mut self, vm: &mut VmSpace, addr: u64, size: usize, timeout: Option<u32>) -> Kr<()> {
        if size < 24 {
            return Err(0x10000008);
        }
        if size > LIMIT {
            return Err(0x1000000e);
        }
        let mut packet = Packet {
            bytes: vec![0; size],
            ..Default::default()
        };
        if !vm.guest_read_bytes(addr, &mut packet.bytes) {
            return Err(0x10000002);
        }
        let mut keep_alive = Vec::new();
        let mut unmap = Vec::new();
        for offset in message::descriptors(&packet.bytes)? {
            let d = &mut packet.bytes[offset..];
            if d[11] == 0 {
                continue;
            }
            let base = u64::from_le_bytes(d[..8].try_into().unwrap());
            let len = u32::from_le_bytes(d[12..16].try_into().unwrap()) as usize;
            if len != 0 {
                let share = d[9] == 1 && d[8] == 0;
                let mapping = if share && let Some(m) = vm.shared_mapping(base, len) {
                    m
                } else {
                    let m = Arc::new(SharedMapping::create(len).map_err(|_| SEND_INVALID_MEMORY)?);
                    vm.export_shared(base, len, m.clone(), share)
                        .map_err(|_| SEND_INVALID_MEMORY)?;
                    m
                };
                packet.mappings.push(mapping.name().to_owned());
                keep_alive.push(mapping);
                if d[8] != 0 {
                    unmap.push((base, len as u64))
                }
            }
            d[..8].fill(0);
        }
        self.value(Request::Send(packet, timeout))?;
        for (base, len) in unmap {
            vm.unmap(base, len)
        }
        Ok(())
    }
}
