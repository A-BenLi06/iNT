//! Mach IPC boundary. Only task-local names and descriptors cross the wire.
//! The same kernel serves standalone library users and sessiond workers.
mod kernel;
mod message;
use crate::runtime::files::FdSnapshot;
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

// Darwin packs Mach structs on 4-byte boundaries even for 64-bit tasks.
pub(crate) fn trailer_size(options: u32) -> u32 {
    match (options >> 24) & 15 {
        0 => 8,
        1 => 12, // sequence number
        2 => 20, // security token
        3 => 52, // audit token
        4 => 60, // port context
        _ => 68, // maximum (MAC policy and labels)
    }
}

pub(crate) fn audit_token(pid: u32) -> [u32; 8] {
    // Mirror the guest's root credentials. All tasks share the synthetic
    // audit session. A session never recycles a PID.
    [0, 0, 0, 0, 0, pid, 100001, 1]
}

pub(crate) fn trailer(options: u32, seqno: u32, pid: u32, context: u64) -> Vec<u8> {
    let size = trailer_size(options);
    let mut bytes = vec![0; size as usize];
    message::put(&mut bytes, 4, size);
    if size >= 12 {
        message::put(&mut bytes, 8, seqno);
    }
    if pid == 0 && size >= 20 {
        // XNU kernel security and audit tokens are {0,1} and all-zero.
        message::put(&mut bytes, 16, 1);
    } else if size >= 52 {
        for (i, value) in audit_token(pid).into_iter().enumerate() {
            message::put(&mut bytes, 20 + 4 * i, value);
        }
    }
    if size >= 60 {
        bytes[52..60].copy_from_slice(&context.to_le_bytes());
    }
    bytes
}

/// The parent transmits a single-use ticket to the child over its private
/// startup pipe. Neither worker is allowed to name a task to copy rights from.
pub(crate) type SpawnTicket = [u8; 16];

#[derive(Serialize, Deserialize, Default)]
pub(crate) struct PortActions {
    pub special: Vec<(u32, u32)>,
    pub registered: Option<[u32; 3]>,
    // Other port actions also require a send right during copyin.
    pub validate: Vec<u32>,
}

#[derive(Serialize, Deserialize)]
pub(crate) enum Request {
    Pid,
    Init,
    Register([u32; 3]),
    Registered(u32),
    Special(u32),
    SetSpecial(u32, u32),
    StagePorts(Option<SpawnTicket>, PortActions),
    InheritPorts(SpawnTicket),
    CancelPorts,
    TaskName(u32),
    TaskPid(u32),
    ProcessGeneration(u32),
    SetImage(String, u32, u32),
    Image(u32),
    Ready(u32),
    SelfPort(u32),
    ThreadPort(u64),
    RetireThread(u64),
    Stats,
    Allocate(u32),
    TimerCreate,
    TimerDestroy(u32),
    TimerArm(u32, u64, u64),
    TimerCancel(u32),
    Modify(u32, u32, i32),
    Deallocate(u32),
    Destroy(u32),
    Insert(u32, u32, u32),
    Member(u32, u32, i32),
    Type(u32),
    Refs(u32, u32),
    Status(u32),
    IsSemaphore(u32),
    MakeFileport(FdSnapshot, Option<usize>),
    OpenFileport(u32),
    ShmOpen(String, bool, bool),
    ShmUnlink(String),
    Limit(u32, u32),
    SetContext(u32, u64, bool),
    AssertGuard(u32, u64),
    Notify(u32, u32, u32, bool),
    NotifySendPossible(u32, u32, u32, bool),
    Backup(u32, u32, u32),
    Publish(String, u32),
    Lookup(String),
    CreateSemaphore(i32, i32),
    DestroySemaphore(u32),
    Semaphore(i32, [u32; 4]),
    Send(Packet, Option<u32>, bool),
    Receive(u32, u32, Option<u32>, u32),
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
    TimerDeadline(u64),
    Image(String, u32, u32),
    Status([u32; 10]),
    Message(Packet, Vec<u8>),
    File(FdSnapshot, Option<usize>),
    Shm(usize),
    TooLarge(u32),
}

enum Service {
    Local(Arc<Kernel>, u64),
    Remote(Connection),
}
pub struct Client {
    service: Service,
    pid: u32,
    endpoint: Option<String>,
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
    pub(crate) fn make_fileport(
        &mut self,
        info: FdSnapshot,
        file: Option<&std::fs::File>,
    ) -> Kr<u32> {
        use std::os::windows::io::AsRawHandle;
        self.value(Request::MakeFileport(
            info,
            file.map(|f| f.as_raw_handle() as usize),
        ))
    }

    pub(crate) fn open_fileport(&mut self, name: u32) -> Kr<(FdSnapshot, Option<std::fs::File>)> {
        use std::os::windows::io::FromRawHandle;
        match self.call(Request::OpenFileport(name)) {
            // The authenticated server duplicates the handle into this worker
            // before replying. It is now exclusively owned by the File.
            Reply::File(info, raw) => Ok((
                info,
                raw.map(|h| unsafe { std::fs::File::from_raw_handle(h as _) }),
            )),
            Reply::Value(Err(e)) => Err(e),
            _ => Err(5),
        }
    }

    pub(crate) fn shm_open(
        &mut self,
        name: String,
        create: bool,
        exclusive: bool,
    ) -> Result<std::fs::File, i32> {
        use std::os::windows::io::FromRawHandle;
        match self.call(Request::ShmOpen(name, create, exclusive)) {
            // Owned duplicate created in this worker by the session server.
            Reply::Shm(h) => Ok(unsafe { std::fs::File::from_raw_handle(h as _) }),
            Reply::Value(Err(e)) => Err(e as i32),
            _ => Err(5),
        }
    }

    pub(crate) fn shm_unlink(&mut self, name: String) -> Result<(), i32> {
        self.value(Request::ShmUnlink(name))
            .map(|_| ())
            .map_err(|e| e as i32)
    }

    fn local(k: Arc<Kernel>) -> Self {
        let task = k.attach();
        Self {
            service: Service::Local(k, task),
            pid: task as u32,
            endpoint: None,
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
            endpoint: None,
        })
    }
    pub(crate) fn configure_child(
        &mut self,
        cmd: &mut std::process::Command,
    ) -> std::io::Result<()> {
        let endpoint = match &self.service {
            Service::Local(k, _) => {
                if self.endpoint.is_none() {
                    self.endpoint = Some(crate::session::listen_with(k)?);
                }
                self.endpoint.as_ref().unwrap()
            }
            Service::Remote(c) => &c.1,
        };
        cmd.env("WSM_SESSION", endpoint);
        Ok(())
    }
    pub fn register_ports(&mut self, ports: [u32; 3]) -> u32 {
        self.code(Request::Register(ports))
    }
    pub fn registered_port(&mut self, index: u32) -> Kr<u32> {
        self.value(Request::Registered(index))
    }
    pub fn claim_init(&mut self) -> Kr<()> {
        self.pid = self.value(Request::Init)?;
        Ok(())
    }
    pub fn bootstrap(&mut self) -> Kr<u32> {
        self.special_port(4)
    }
    pub fn set_bootstrap(&mut self, name: u32) -> Kr<u32> {
        self.set_special_port(4, name)
    }
    pub(crate) fn special_port(&mut self, slot: u32) -> Kr<u32> {
        self.value(Request::Special(slot))
    }
    pub(crate) fn set_special_port(&mut self, slot: u32, name: u32) -> Kr<u32> {
        self.value(Request::SetSpecial(slot, name))
    }
    pub(crate) fn stage_ports(
        &mut self,
        ticket: Option<SpawnTicket>,
        actions: PortActions,
    ) -> Kr<u32> {
        self.value(Request::StagePorts(ticket, actions))
    }
    pub(crate) fn inherit_ports(&mut self, ticket: SpawnTicket) -> Kr<u32> {
        self.value(Request::InheritPorts(ticket))
    }
    pub(crate) fn cancel_ports(&mut self) {
        self.code(Request::CancelPorts);
    }
    pub(crate) fn set_image(&mut self, path: &str, parent: u32, group: u32) {
        self.code(Request::SetImage(path.into(), parent, group));
    }
    pub(crate) fn image(&mut self, pid: u32) -> Option<(String, u32, u32)> {
        match self.call(Request::Image(pid)) {
            Reply::Image(path, parent, group) => Some((path, parent, group)),
            _ => None,
        }
    }
    pub(crate) fn task_name(&mut self, pid: u32) -> Kr<u32> {
        self.value(Request::TaskName(pid))
    }
    pub(crate) fn task_pid(&mut self, port: u32) -> Kr<u32> {
        self.value(Request::TaskPid(port))
    }
    pub fn process_alive(&mut self, pid: u32) -> bool {
        self.process_generation(pid).is_some()
    }
    pub(crate) fn process_generation(&mut self, pid: u32) -> Option<u32> {
        self.value(Request::ProcessGeneration(pid)).ok()
    }
    pub fn ready_port(&mut self, name: u32) -> Kr<u32> {
        self.value(Request::Ready(name))
    }
    pub(crate) fn queued_size(&mut self, name: u32) -> Option<u32> {
        // A zero-capacity MACH_RCV_LARGE probe leaves the message queued.
        match self.call(Request::Receive(name, 0, Some(0), 4)) {
            Reply::TooLarge(size) => Some(size),
            _ => None,
        }
    }
    pub fn pid(&self) -> u32 {
        self.pid
    }
    pub fn self_port(&mut self, name: u32) -> Kr<u32> {
        self.value(Request::SelfPort(name))
    }
    pub(crate) fn thread_port(&mut self, id: u64) -> Kr<u32> {
        self.value(Request::ThreadPort(id))
    }
    pub(crate) fn retire_thread(&mut self, id: u64) {
        self.code(Request::RetireThread(id));
    }
    pub fn is_semaphore(&mut self, name: u32) -> bool {
        self.value(Request::IsSemaphore(name)) == Ok(1)
    }
    pub(crate) fn set_context(&mut self, name: u32, context: u64, strict: bool) -> u32 {
        self.code(Request::SetContext(name, context, strict))
    }
    pub(crate) fn assert_guard(&mut self, name: u32, guard: u64) -> u32 {
        self.code(Request::AssertGuard(name, guard))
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
    pub(crate) fn timer_create(&mut self) -> u32 {
        self.value(Request::TimerCreate).unwrap_or(0)
    }
    pub(crate) fn timer_destroy(&mut self, name: u32) -> u32 {
        self.code(Request::TimerDestroy(name))
    }
    pub(crate) fn timer_arm(&mut self, name: u32, deadline: u64, now: u64) -> u32 {
        self.code(Request::TimerArm(name, deadline, now))
    }
    pub(crate) fn timer_cancel(&mut self, name: u32) -> Kr<u64> {
        match self.call(Request::TimerCancel(name)) {
            Reply::TimerDeadline(deadline) => Ok(deadline),
            Reply::Value(Err(code)) => Err(code),
            _ => Err(5),
        }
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
    pub(crate) fn notify_port_destroyed(
        &mut self,
        name: u32,
        notify: u32,
        disposition: u32,
        sync: u32,
    ) -> Kr<u32> {
        if sync != 0 {
            return Err(INVALID_VALUE);
        }
        self.value(Request::Backup(name, notify, disposition))
    }
    pub(crate) fn notify_send_possible(
        &mut self,
        name: u32,
        notify: u32,
        disposition: u32,
        immediate: bool,
    ) -> Kr<u32> {
        self.value(Request::NotifySendPossible(
            name,
            notify,
            disposition,
            immediate,
        ))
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
            if let Err(e) = self.send(vm, send, send_size as usize, timeout, options & 0x80 != 0) {
                return e;
            }
        }
        if options & 2 != 0 {
            let timeout = (options & 0x100 != 0).then_some(timeout_ms);
            match self.call(Request::Receive(
                recv_name,
                recv_size,
                timeout,
                options as u32,
            )) {
                Reply::Message(packet, trailer) => {
                    let result = message::copy_out(vm, recv, packet, trailer);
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

    fn send(
        &mut self,
        vm: &mut VmSpace,
        addr: u64,
        size: usize,
        timeout: Option<u32>,
        notify: bool,
    ) -> Kr<()> {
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
        self.value(Request::Send(packet, timeout, notify))?;
        for (base, len) in unmap {
            vm.unmap(base, len)
        }
        Ok(())
    }
}

#[cfg(test)]
mod spawn_tests {
    use super::*;

    #[test]
    fn staged_rights_are_single_use_and_survive_parent_reregistration() {
        let kernel = Arc::new(Kernel::default());
        let mut init = Client::local(kernel.clone());
        init.claim_init().unwrap();
        let port = init.allocate(1).unwrap();
        assert_eq!(init.insert(port, port, 20), 0);
        assert_eq!(init.register_ports([port, 0, 0]), 0);
        init.set_bootstrap(port).unwrap();
        let mut child = Client::local(kernel.clone());
        let mut other = Client::local(kernel.clone());
        let ticket = [0x12; 16];
        init.stage_ports(Some(ticket), PortActions::default())
            .unwrap();
        init.set_bootstrap(0).unwrap();
        assert_eq!(init.register_ports([0; 3]), 0);
        assert!(other.inherit_ports([0; 16]).is_err());
        assert_eq!(child.inherit_ports(ticket), Ok(1));
        assert!(other.inherit_ports(ticket).is_err());
        assert_eq!(other.registered_port(0), Ok(0));
        let inherited = child.registered_port(0).unwrap();
        assert_ne!(inherited, 0);
        assert_eq!(child.bootstrap(), Ok(inherited));
        assert_eq!(child.refs(inherited, 0), Ok(2));
        assert_eq!(init.destroy(port), 0);
        assert_eq!(child.refs(inherited, 4), Ok(2));
        assert_eq!(child.registered_port(0), Ok(u32::MAX));
        init.stage_ports(Some(ticket), PortActions::default())
            .unwrap();
        init.cancel_ports();
        assert!(other.inherit_ports(ticket).is_err());
    }
}
