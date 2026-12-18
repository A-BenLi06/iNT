use super::*;
use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::sync::{Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant};

type Id = u64;
mod fileport;

#[derive(Default)]
pub(crate) struct Kernel {
    state: Mutex<State>,
    changed: Condvar,
}
#[derive(Default)]
struct State {
    timers: BTreeMap<Id, Option<(Instant, u64)>>,
    fileports: BTreeMap<Id, fileport::Fileport>,
    shm: BTreeMap<String, std::fs::File>,
    next_task: Id,
    init: Option<Id>,
    next_id: Id,
    tasks: BTreeMap<Id, Task>,
    ports: BTreeMap<Id, Port>,
    services: BTreeMap<String, Id>,
}
#[derive(Default)]
struct Task {
    name_port: Id,
    image: Option<(String, u32, u32)>,
    exec_generation: u32,
    worker: Option<std::os::windows::io::OwnedHandle>,
    ports: TaskPorts,
    staged: Option<(SpawnTicket, TaskPorts)>,
    space: Space,
    threads: BTreeMap<u64, Id>,
    // Keep the section alive until the receiver has opened its own view.
    pending: Vec<SharedMapping>,
    // Rights copied out for the current message, in case guest copyout faults.
    grants: Vec<(u32, u32)>,
}
// Stashed send rights refer to kernel objects, never task-local names.
#[derive(Copy, Clone, Default)]
struct TaskPorts {
    special: [Id; 12],
    registered: [Id; 3],
}

impl TaskPorts {
    fn set(&mut self, slot: u32, id: Id) -> Kr<()> {
        match slot {
            9 if self.special[9] != 0 => return Err(8),
            2 | 4 | 9..=11 => self.special[slot as usize] = id,
            _ => return Err(4),
        }
        Ok(())
    }

    fn objects(&self) -> impl Iterator<Item = &Id> {
        self.special.iter().chain(&self.registered)
    }
}

impl Task {
    fn stashed(&self) -> impl Iterator<Item = &Id> {
        self.ports
            .objects()
            .chain(self.staged.iter().flat_map(|(_, ports)| ports.objects()))
    }
}

#[derive(Clone, Default)]
struct Space {
    next: u32,
    names: BTreeMap<u32, Right>,
    notifications: BTreeMap<u32, Notification>,
    reserved: BTreeMap<u32, Id>,
}
#[derive(Clone)]
enum Right {
    Port {
        object: Id,
        receive: bool,
        sends: u16,
        sets: BTreeSet<u32>,
    },
    Once(Id),
    Set,
    Dead(u16),
}

// Send-possible and dead-name requests share a single send-once right
// per task-local name. Either request turns into DEAD_NAME on port death.
#[derive(Clone, Copy)]
struct Notification {
    target: Id,
    kind: NotificationKind,
}
#[derive(Clone, Copy)]
enum NotificationKind {
    DeadName,
    SendPossible { armed: bool },
}

#[derive(Default)]
struct Port {
    // The send-once notification follows the port when its receive right moves.
    backup: Option<Id>,
    seqno: u32,
    context: u64,
    strict_guard: bool,
    limit: Option<u32>,
    kernel_owner: Option<Id>,
    semaphore: Option<Semaphore>,
    queue: VecDeque<Message>,
    // A receive right in transit is owned by its destination queue.
    transit: Option<Id>,
}
struct Semaphore {
    count: u32,
    waiters: VecDeque<Id>,
    ready: BTreeSet<Id>,
}
struct Message {
    sender_pid: u32,
    packet: Packet,
    transfers: Vec<(usize, Transfer)>,
    mappings: Vec<SharedMapping>,
    sequence: Id,
}
#[derive(Clone, Copy)]
struct Transfer {
    id: Id,
    kind: u8,
}
impl Right {
    fn counts(&self) -> [u32; 5] {
        match self {
            Self::Port { sends, receive, .. } => [(*sends).into(), (*receive).into(), 0, 0, 0],
            Self::Once(_) => [0, 0, 1, 0, 0],
            Self::Set => [0, 0, 0, 1, 0],
            Self::Dead(n) => [0, 0, 0, 0, (*n).into()],
        }
    }
    fn object(&self) -> Option<Id> {
        match self {
            Self::Port { object, .. } | Self::Once(object) => Some(*object),
            _ => None,
        }
    }
    fn receiver(&self) -> Kr<Id> {
        match self {
            Self::Port {
                object,
                receive: true,
                ..
            } => Ok(*object),
            _ => Err(INVALID_RIGHT),
        }
    }
}
fn updated(count: u16, delta: i32) -> Kr<u16> {
    if delta < -(count as i32) || delta > 65535 {
        return Err(INVALID_VALUE);
    }
    if count == 65535 && delta != -65535 {
        return Ok(count);
    }
    Ok((count as i32 + delta).min(65535) as u16)
}
impl Space {
    fn copy_send(&self, name: u32) -> Kr<Id> {
        match name {
            0 => Ok(0),
            u32::MAX => Ok(Id::MAX),
            _ => match self.get(name)? {
                Right::Port {
                    object, sends: 1.., ..
                } => Ok(*object),
                _ => Err(INVALID_RIGHT),
            },
        }
    }

    fn registered(&self, [a, b, c]: [u32; 3]) -> Kr<[Id; 3]> {
        Ok([self.copy_send(a)?, self.copy_send(b)?, self.copy_send(c)?])
    }

    fn get(&self, n: u32) -> Kr<&Right> {
        self.names.get(&n).ok_or(INVALID_NAME)
    }
    fn remove(&mut self, n: u32) {
        self.names.remove(&n);
        self.notifications.remove(&n);
    }
    fn add(&mut self, r: Right) -> u32 {
        loop {
            let n = self.next;
            self.next = self.next.wrapping_add(0x100);
            if let std::collections::btree_map::Entry::Vacant(e) = self.names.entry(n) {
                e.insert(r);
                return n;
            }
        }
    }
    fn grant(&mut self, t: Transfer) -> u32 {
        if t.kind == 18 {
            return self.add(Right::Once(t.id));
        }
        for (&n, r) in &mut self.names {
            if let Right::Port {
                object,
                receive,
                sends,
                ..
            } = r
                && *object == t.id
            {
                if t.kind == 16 {
                    *receive = true
                } else {
                    *sends = sends.saturating_add(1)
                }
                return n;
            }
        }
        let right = Right::Port {
            object: t.id,
            receive: t.kind == 16,
            sends: (t.kind == 17) as u16,
            sets: Default::default(),
        };
        if let Some((&name, _)) = self.reserved.iter().find(|(_, id)| **id == t.id) {
            self.names.insert(name, right);
            name
        } else {
            self.add(right)
        }
    }
    fn take(&mut self, n: u32, disposition: u32) -> Kr<Transfer> {
        let right = self.names.get_mut(&n).ok_or(INVALID_NAME)?;
        let id = right.object().ok_or(INVALID_RIGHT)?;
        let kind = match (disposition, right) {
            (16, Right::Port { receive, sets, .. }) if *receive => {
                *receive = false;
                sets.clear();
                16
            }
            (17 | 19, Right::Port { sends, .. }) if *sends > 0 => {
                if disposition == 17 {
                    *sends = updated(*sends, -1)?
                }
                17
            }
            (18, Right::Once(_)) => {
                self.remove(n);
                18
            }
            (20 | 21, Right::Port { receive: true, .. }) => disposition as u8 - 3,
            _ => return Err(INVALID_RIGHT),
        };
        if matches!(
            self.names.get(&n),
            Some(Right::Port {
                receive: false,
                sends: 0,
                ..
            })
        ) {
            self.remove(n)
        }
        Ok(Transfer { id, kind })
    }
    fn insert(&mut self, n: u32, source: u32, d: u32) -> Kr<u32> {
        if n == 0 || n == u32::MAX {
            return Err(INVALID_NAME);
        }
        let mut space = self.clone();
        let t = space.take(source, d)?;
        if space.reserved.contains_key(&n) && space.reserved[&n] != t.id
            || n != source && space.reserved.contains_key(&source)
        {
            return Err(13);
        }
        if t.kind != 18
            && let Some((&other, _)) = space
                .names
                .iter()
                .find(|(_, r)| matches!(r,Right::Port{object,..} if *object==t.id))
        {
            if other != n {
                return Err(13);
            }
            if space.grant(t) != n {
                return Err(13);
            }
        } else {
            if space.names.contains_key(&n) {
                return Err(13);
            }
            let r = if t.kind == 18 {
                Right::Once(t.id)
            } else {
                Right::Port {
                    object: t.id,
                    receive: t.kind == 16,
                    sends: (t.kind == 17) as u16,
                    sets: Default::default(),
                }
            };
            space.names.insert(n, r);
        }
        *self = space;
        Ok(0)
    }
    fn member(&mut self, n: u32, set: u32, op: i32) -> Kr<u32> {
        if (set != 0 || op != -20) && !matches!(self.get(set)?, Right::Set) {
            return Err(INVALID_RIGHT);
        }
        let Right::Port {
            receive: true,
            sets,
            ..
        } = self.names.get_mut(&n).ok_or(INVALID_NAME)?
        else {
            return Err(INVALID_RIGHT);
        };
        match op {
            -20 => {
                if set == 0 && sets.is_empty() {
                    return Err(12);
                }
                sets.clear();
                if set != 0 {
                    sets.insert(set);
                }
            }
            -22 => {
                if !sets.insert(set) {
                    return Err(11);
                }
            }
            -23 => {
                if !sets.remove(&set) {
                    return Err(12);
                }
            }
            _ => return Err(4),
        }
        Ok(0)
    }
    fn notify(&mut self, n: u32, notify: u32, d: u32, kind: NotificationKind) -> Kr<u32> {
        if !matches!(self.get(n)?, Right::Port { .. } | Right::Once(_)) {
            return Err(INVALID_RIGHT);
        }
        let old = if notify == 0 {
            self.notifications.remove(&n)
        } else {
            if !matches!(d, 18 | 21) || n == notify && d == 18 {
                return Err(INVALID_RIGHT);
            }
            let t = self.take(notify, d)?;
            self.notifications
                .insert(n, Notification { target: t.id, kind })
        };
        Ok(old.map_or(0, |old| {
            self.grant(Transfer {
                id: old.target,
                kind: 18,
            })
        }))
    }
}

impl State {
    fn serial(&mut self) -> Id {
        self.next_id += 1;
        self.next_id
    }
    fn port(&mut self, p: Port) -> Id {
        let id = self.serial();
        self.ports.insert(id, p);
        id
    }
    fn space(&mut self, task: Id) -> &mut Space {
        &mut self.tasks.get_mut(&task).unwrap().space
    }
    fn stats(&self) -> Stats {
        let mut stats = Stats {
            tasks: self.tasks.len(),
            ports: self.ports.len(),
            ..Default::default()
        };
        for p in self.ports.values() {
            stats.messages += p.queue.len();
            stats.mappings += p.queue.iter().map(|m| m.mappings.len()).sum::<usize>();
            if let Some(s) = &p.semaphore {
                stats.waiters += s.waiters.len()
            }
        }
        stats.mappings += self.tasks.values().map(|t| t.pending.len()).sum::<usize>();
        stats
    }
    fn kill(&mut self, ids: impl IntoIterator<Item = Id>) {
        let mut todo: Vec<_> = ids.into_iter().collect();
        while let Some(id) = todo.pop() {
            if let Some(target) = self.ports.get_mut(&id).and_then(|p| p.backup.take()) {
                // A backup participates in the same cycle check as MOVE_RECEIVE.
                // A dead target or a cycle leaves no reachable receiver.
                let mut next = Some(target);
                while let Some(ancestor) = next {
                    if ancestor == id {
                        break;
                    }
                    next = self.ports.get(&ancestor).and_then(|p| p.transit);
                }
                if next.is_none() && self.ports.contains_key(&target) {
                    let seq = self.serial();
                    self.ports.get_mut(&id).unwrap().transit = Some(target);
                    self.ports
                        .get_mut(&target)
                        .unwrap()
                        .queue
                        .push_back(Message::port_destroyed(seq, id));
                    continue;
                }
            }
            self.fileports.remove(&id);
            self.timers.remove(&id);
            let Some(p) = self.ports.remove(&id) else {
                continue;
            };
            self.services.retain(|_, v| *v != id);
            for msg in p.queue {
                todo.extend(msg.receivers())
            }
            let mut notices = Vec::new();
            for task in self.tasks.values_mut() {
                let s = &mut task.space;
                s.notifications.retain(|_, request| request.target != id);
                s.names.retain(|&n, r| {
                    if r.object() != Some(id) {
                        return true;
                    }
                    let mut refs = match r {
                        Right::Port { sends, .. } => *sends,
                        _ => 1,
                    };
                    if let Some(request) = s.notifications.remove(&n) {
                        notices.push((request.target, n));
                        refs = refs.saturating_add(1);
                    }
                    *r = Right::Dead(refs);
                    refs != 0
                });
            }
            for (target, n) in notices {
                let sequence = self.serial();
                if let Some(dest) = self.ports.get_mut(&target) {
                    dest.queue.push_back(Message::dead_name(sequence, n));
                }
            }
        }
    }
    fn modify(&mut self, task: Id, n: u32, right: u32, delta: i32) -> Kr<u32> {
        if matches!(n, 0 | u32::MAX) && matches!(right, 0 | 2) {
            return Ok(0);
        }
        let s = self.space(task);
        let r = s.names.get_mut(&n).ok_or(INVALID_NAME)?;
        if r.counts().get(right as usize).copied().unwrap_or(0) == 0 {
            return Err(INVALID_RIGHT);
        }
        if delta == 0 {
            return Ok(0);
        }
        match (right, r) {
            (0, Right::Port { sends, receive, .. }) => {
                *sends = updated(*sends, delta)?;
                if *sends == 0 && !*receive {
                    s.remove(n)
                }
            }
            (4, Right::Dead(refs)) => {
                *refs = updated(*refs, delta)?;
                if *refs == 0 {
                    s.remove(n)
                }
            }
            (_, _) if delta != -1 => return Err(INVALID_VALUE),
            (1, Right::Port { object, .. }) => {
                let id = *object;
                // Preserve local send rights if the port has a live backup.
                s.take(n, 16)?;
                self.kill([id])
            }
            (3, Right::Set) => {
                s.remove(n);
                for r in s.names.values_mut() {
                    if let Right::Port { sets, .. } = r {
                        sets.remove(&n);
                    }
                }
            }
            (2, _) => s.remove(n),
            _ => return Err(INVALID_RIGHT),
        }
        Ok(0)
    }
    fn copyout_send(&mut self, t: Id, id: Id) -> Kr<u32> {
        if id == 0 {
            Ok(0)
        } else if !self.ports.contains_key(&id) {
            Ok(u32::MAX)
        } else {
            Ok(self.space(t).grant(Transfer { id, kind: 17 }))
        }
    }

    fn stage_ports(&mut self, t: Id, ticket: Option<SpawnTicket>, actions: PortActions) -> Kr<u32> {
        let task = self.tasks.get_mut(&t).unwrap();
        let mut ports = task.ports;
        if ticket.is_some() {
            // Only the bootstrap, task-access and host slots are inherited.
            ports.special[10..].fill(0);
        }
        if let Some(names) = actions.registered {
            ports.registered = task.space.registered(names)?;
        }
        for (slot, name) in actions.special {
            ports.set(slot, task.space.copy_send(name)?)?;
        }
        for name in actions.validate {
            task.space.copy_send(name)?;
        }
        if let Some(ticket) = ticket {
            task.staged = Some((ticket, ports));
        } else {
            // SETEXEC commits all overrides together after loading the new image.
            task.ports = ports;
            task.exec_generation = task.exec_generation.wrapping_add(1);
        }
        Ok(0)
    }

    // The kernel emits at most one outstanding mk_timer_expire_msg_t per
    // timer. Delivery uses the ordinary receive queue, including port sets.
    fn expire_timers(&mut self) {
        let now = Instant::now();
        for (&id, arm) in &mut self.timers {
            if arm.is_some_and(|(when, _)| when <= now) {
                *arm = None;
                let queue = &mut self.ports.get_mut(&id).unwrap().queue;
                if queue
                    .iter()
                    .any(|msg| msg.sender_pid == 0 && msg.packet.bytes.len() == 48)
                {
                    continue;
                }
                let mut bytes = vec![0; 48];
                message::put(&mut bytes, 0, 17 << 8);
                message::put(&mut bytes, 4, 48);
                self.next_id += 1;
                queue.push_back(Message {
                    sender_pid: 0,
                    packet: Packet {
                        bytes,
                        ..Default::default()
                    },
                    transfers: vec![],
                    mappings: vec![],
                    sequence: self.next_id,
                });
            }
        }
    }

    fn simple(&mut self, t: Id, req: Request) -> Kr<u32> {
        let s = self.space(t);
        match req {
            Request::Pid => Ok(if self.init == Some(t) { 1 } else { t as u32 }),
            Request::Register(names) => {
                let registered = s.registered(names)?;
                self.tasks.get_mut(&t).unwrap().ports.registered = registered;
                Ok(0)
            }
            Request::Registered(i) => {
                let id = *self.tasks[&t]
                    .ports
                    .registered
                    .get(i as usize)
                    .ok_or(INVALID_VALUE)?;
                self.copyout_send(t, id)
            }
            Request::StagePorts(ticket, actions) => self.stage_ports(t, ticket, actions),
            Request::CancelPorts => {
                self.tasks.get_mut(&t).unwrap().staged = None;
                Ok(0)
            }
            Request::InheritPorts(ticket) => {
                let (&parent, task) = self
                    .tasks
                    .iter_mut()
                    .find(|(_, task)| task.staged.is_some_and(|(key, _)| key == ticket))
                    .ok_or(INVALID_VALUE)?;
                let (_, ports) = task.staged.take().unwrap();
                self.tasks.get_mut(&t).unwrap().ports = ports;
                Ok(if self.init == Some(parent) {
                    1
                } else {
                    parent as u32
                })
            }
            Request::Init => {
                if self.init.is_some() || t != 100 {
                    return Err(8);
                }
                self.init = Some(t);
                Ok(1)
            }
            Request::TaskPid(name) => {
                let id = s.copy_send(name)?;
                let owner = self
                    .ports
                    .get(&id)
                    .and_then(|p| p.kernel_owner)
                    .ok_or(4u32)?;
                let target = self.tasks.get(&owner).ok_or(16u32)?;
                if target.name_port != id && target.space.reserved.get(&0x103) != Some(&id) {
                    return Err(4);
                }
                Ok(if self.init == Some(owner) {
                    1
                } else {
                    owner as u32
                })
            }
            Request::ProcessGeneration(pid) | Request::TaskName(pid) => {
                let id = if pid == 1 {
                    self.init
                } else {
                    Some(pid as Id).filter(|id| Some(*id) != self.init)
                };
                let task = id.and_then(|id| self.tasks.get(&id)).ok_or(16u32)?;
                if matches!(req, Request::TaskName(_)) {
                    self.copyout_send(t, task.name_port)
                } else {
                    Ok(task.exec_generation)
                }
            }
            Request::Ready(name) => Ok(self.ready(t, name)?.map_or(0, |(member, _)| member)),
            Request::Special(slot) => {
                let id = *self.tasks[&t]
                    .ports
                    .special
                    .get(slot as usize)
                    .ok_or(INVALID_VALUE)?;
                self.copyout_send(t, id)
            }
            Request::SetSpecial(slot, name) => {
                let id = s.copy_send(name)?;
                self.tasks.get_mut(&t).unwrap().ports.set(slot, id)?;
                Ok(0)
            }
            Request::SelfPort(name) => {
                let id = *s.reserved.get(&name).ok_or(INVALID_NAME)?;
                Ok(s.grant(Transfer { id, kind: 17 }))
            }
            Request::ThreadPort(tid) => {
                let id = match self.tasks[&t].threads.get(&tid) {
                    Some(&id) => id,
                    None => {
                        let id = self.port(Port {
                            kernel_owner: Some(t),
                            ..Default::default()
                        });
                        self.tasks.get_mut(&t).unwrap().threads.insert(tid, id);
                        id
                    }
                };
                Ok(self.space(t).grant(Transfer { id, kind: 17 }))
            }
            Request::RetireThread(tid) => {
                let id = self
                    .tasks
                    .get_mut(&t)
                    .unwrap()
                    .threads
                    .remove(&tid)
                    .ok_or(INVALID_NAME)?;
                self.kill([id]);
                Ok(0)
            }
            Request::IsSemaphore(n) => Ok(self.sem_id(t, n).is_ok() as u32),
            Request::SetContext(n, context, strict) => {
                let id = s.get(n)?.receiver()?;
                let port = self.ports.get_mut(&id).unwrap();
                port.context = context;
                port.strict_guard = strict;
                Ok(0)
            }
            Request::AssertGuard(n, guard) => {
                let id = s.get(n)?.receiver()?;
                let port = &self.ports[&id];
                if !port.strict_guard || guard != port.context {
                    return Err(4);
                }
                Ok(0)
            }
            Request::Limit(n, limit) => {
                if limit > 1024 {
                    return Err(4);
                }
                let id = s.get(n)?.receiver()?;
                self.ports.get_mut(&id).unwrap().limit = Some(limit);
                self.wake_senders(id);
                Ok(0)
            }
            Request::TimerCreate => {
                let id = self.port(Port::default());
                self.timers.insert(id, None);
                Ok(self.space(t).grant(Transfer { id, kind: 16 }))
            }
            Request::TimerDestroy(name) => {
                let id = s.get(name)?.receiver()?;
                if !self.timers.contains_key(&id) {
                    return Err(4);
                }
                self.simple(t, Request::Destroy(name))
            }
            Request::TimerArm(name, deadline, now) => {
                use crate::commpage::APPLE_TIMEBASE_HZ;
                let id = s.get(name)?.receiver()?;
                let timer = self.timers.get_mut(&id).ok_or(4u32)?;
                let ticks = deadline.saturating_sub(now);
                let delay = Duration::new(
                    ticks / APPLE_TIMEBASE_HZ,
                    ((ticks % APPLE_TIMEBASE_HZ) * 1_000_000_000).div_ceil(APPLE_TIMEBASE_HZ)
                        as u32,
                );
                *timer = Some((Instant::now().checked_add(delay).ok_or(4u32)?, deadline));
                Ok(0)
            }
            Request::Allocate(1) => {
                let id = self.port(Port::default());
                Ok(self.space(t).grant(Transfer { id, kind: 16 }))
            }
            Request::Allocate(3) => Ok(s.add(Right::Set)),
            Request::Allocate(4) => Ok(s.add(Right::Dead(1))),
            Request::Modify(n, r, d) => self.modify(t, n, r, d),
            Request::Destroy(n) => {
                if matches!(s.get(n)?, Right::Set) {
                    return self.modify(t, n, 3, -1);
                }
                let id = s.get(n)?.receiver().ok();
                s.remove(n);
                self.kill(id);
                Ok(0)
            }
            Request::Deallocate(n) => {
                if n == 0 || n == u32::MAX {
                    return Ok(0);
                }
                let r = match s.get(n)? {
                    Right::Once(_) => 2,
                    Right::Dead(_) => 4,
                    _ => 0,
                };
                self.modify(t, n, r, -1)
            }
            Request::Insert(n, source, d) => s.insert(n, source, d),
            Request::Member(n, set, op) => s.member(n, set, op),
            Request::Type(n) => Ok(s
                .get(n)?
                .counts()
                .iter()
                .enumerate()
                .fold(0, |v, (i, &c)| v | (((c > 0) as u32) << (16 + i)))),
            Request::Refs(n, r) => s
                .get(n)?
                .counts()
                .get(r as usize)
                .copied()
                .ok_or(INVALID_RIGHT),
            Request::Backup(n, target, d) => {
                let id = s.get(n)?.receiver()?;
                if self.ports[&id].backup.is_some() {
                    return Err(5); // KERN_FAILURE on duplicate registration
                }
                if target != 0 {
                    if !matches!(d, 18 | 21) {
                        return Err(INVALID_RIGHT);
                    }
                    let backup = self.space(t).take(target, d)?;
                    self.ports.get_mut(&id).unwrap().backup = Some(backup.id);
                }
                Ok(0)
            }
            Request::Notify(n, target, d, immediate)
            | Request::NotifySendPossible(n, target, d, immediate) => {
                let possible = matches!(req, Request::NotifySendPossible(..));
                if target == 0 && !s.notifications.contains_key(&n) {
                    s.get(n)?;
                    return Ok(0);
                }
                if let Right::Dead(count) = *s.get(n)? {
                    if !(immediate || possible) || target == 0 || !matches!(d, 18 | 21) {
                        return Err(INVALID_RIGHT);
                    }
                    let id = s.take(target, d)?.id;
                    s.names.insert(n, Right::Dead(count.saturating_add(1)));
                    let seq = self.serial();
                    self.ports
                        .get_mut(&id)
                        .unwrap()
                        .queue
                        .push_back(Message::dead_name(seq, n));
                    return Ok(0);
                }
                let kind = if possible {
                    NotificationKind::SendPossible { armed: immediate }
                } else {
                    NotificationKind::DeadName
                };
                let prev = s.notify(n, target, d, kind)?;
                if possible && immediate && target != 0 {
                    let right = s.get(n)?;
                    let id = right.object().ok_or(INVALID_RIGHT)?;
                    let once = matches!(right, Right::Once(_));
                    let port = &self.ports[&id];
                    if once || port.kernel_owner.is_some() || !port.full() {
                        let request = self.space(t).notifications.remove(&n).unwrap();
                        self.send_possible(request.target, n);
                    }
                }
                Ok(prev)
            }
            Request::Publish(key, n) => {
                let id = s.get(n)?.receiver()?;
                if self.services.contains_key(&key) {
                    return Err(13);
                }
                self.services.insert(key, id);
                Ok(0)
            }
            Request::Lookup(key) => {
                let id = *self.services.get(&key).ok_or(INVALID_NAME)?;
                Ok(self.space(t).grant(Transfer { id, kind: 17 }))
            }
            Request::MakeFileport(info, raw) => self.make_fileport(t, info, raw),
            Request::ShmUnlink(name) => self.shm.remove(&name).map(|_| 0).ok_or(2),
            Request::CreateSemaphore(policy, value) => {
                if value < 0 || !matches!(policy, 0 | 2 | 4 | 6) {
                    return Err(4);
                }
                let id = self.port(Port {
                    kernel_owner: Some(t),
                    semaphore: Some(Semaphore {
                        count: value as u32,
                        waiters: Default::default(),
                        ready: Default::default(),
                    }),
                    ..Default::default()
                });
                Ok(self.space(t).grant(Transfer { id, kind: 17 }))
            }
            Request::DestroySemaphore(n) => {
                let id = self
                    .sem_id(t, n)
                    .map_err(|e| if e == 20 { 4 } else { SEND_INVALID_RIGHT })?;
                if self.ports[&id].kernel_owner != Some(t) {
                    return Err(4);
                }
                self.space(t).take(n, 17)?;
                self.kill([id]);
                Ok(0)
            }
            Request::FinishReceive(success) => {
                let task = self.tasks.get_mut(&t).unwrap();
                task.pending.clear();
                let grants = std::mem::take(&mut task.grants);
                if !success {
                    for (n, right) in grants.into_iter().rev() {
                        // Port death may have converted a newly granted send right.
                        let right = if matches!(self.space(t).get(n), Ok(Right::Dead(_))) {
                            4
                        } else {
                            right
                        };
                        let _ = self.modify(t, n, right, -1);
                    }
                }
                Ok(0)
            }
            _ => Err(4),
        }
    }
    fn sem_id(&self, t: Id, n: u32) -> Kr<Id> {
        let Right::Port {
            object, sends: 1.., ..
        } = self.tasks[&t].space.get(n)?
        else {
            return Err(INVALID_RIGHT);
        };
        self.ports[object].semaphore.as_ref().ok_or(20u32)?;
        Ok(*object)
    }
    fn sem(&mut self, id: Id) -> Kr<&mut Semaphore> {
        self.ports
            .get_mut(&id)
            .and_then(|p| p.semaphore.as_mut())
            .ok_or(37)
    }
}
impl Kernel {
    pub(crate) fn attach(&self) -> Id {
        self.attach_process(fileport::process(std::process::id()))
    }
    fn attach_process(&self, worker: Option<std::os::windows::io::OwnedHandle>) -> Id {
        let mut state = self.state.lock().unwrap();
        let t = state.next_task + 100;
        state.next_task += 1;
        let mut task = Task {
            // Name rights permit identification without granting task control.
            name_port: state.port(Port {
                kernel_owner: Some(t),
                ..Default::default()
            }),
            worker,
            ..Task::default()
        };
        for name in [0x103, 0x203, 0x303, 0x403, 0x503] {
            let id = state.port(Port {
                kernel_owner: Some(t),
                ..Default::default()
            });
            task.space.reserved.insert(name, id);
            task.space.grant(Transfer { id, kind: 17 });
        }
        // A worker attached directly by the session host joins init's
        // bootstrap namespace. spawn subsequently installs the parent's snapshot.
        if let Some(init) = state.init {
            let ports = &state.tasks[&init].ports;
            task.ports.special[4] = ports.special[4];
            if ports.special[4] == 0 {
                // launchd publishes the system bootstrap server through the
                // first registered port and clears its own bootstrap slot.
                task.ports.special[4] = ports.registered[0];
            }
        }
        task.space.next = 0x1003;
        state.tasks.insert(t, task);
        t
    }
    pub(crate) fn detach(&self, t: Id) {
        let mut state = self.state.lock().unwrap();
        if let Some(task) = state.tasks.remove(&t) {
            if state.init == Some(t) {
                state.init = None;
            }
            let mut dead: Vec<_> = task
                .space
                .names
                .values()
                .filter_map(|r| r.receiver().ok())
                .collect();
            for (&id, port) in &mut state.ports {
                if port.kernel_owner == Some(t) {
                    dead.push(id)
                }
                if let Some(sem) = &mut port.semaphore {
                    sem.waiters.retain(|&x| x != t);
                    sem.ready.remove(&t);
                }
            }
            state.kill(dead);
            state.collect_fileports();
            self.changed.notify_all();
        }
    }
    pub(crate) fn dispatch(&self, t: Id, req: Request) -> Reply {
        let mut state = self.state.lock().unwrap();
        if !state.tasks.contains_key(&t) {
            return Reply::Value(Err(INVALID_NAME));
        }
        state.expire_timers();
        let result = match req {
            Request::TimerCancel(name) => {
                let deadline = state
                    .space(t)
                    .get(name)
                    .and_then(Right::receiver)
                    .and_then(|id| state.timers.get_mut(&id).ok_or(4u32));
                match deadline {
                    Ok(timer) => Reply::TimerDeadline(timer.take().map_or(0, |(_, ticks)| ticks)),
                    Err(kr) => Reply::Value(Err(kr)),
                }
            }
            Request::Stats => return Reply::Stats(state.stats()),
            Request::SetImage(path, parent, group) => {
                state.tasks.get_mut(&t).unwrap().image = Some((path, parent, group));
                return Reply::Value(Ok(0));
            }
            Request::Image(pid) => {
                let id = if pid == 1 {
                    state.init
                } else {
                    Some(pid as Id).filter(|id| Some(*id) != state.init)
                };
                return match id
                    .and_then(|id| state.tasks.get(&id))
                    .and_then(|task| task.image.clone())
                {
                    Some((path, parent, group)) => Reply::Image(path, parent, group),
                    None => Reply::Value(Err(16)),
                };
            }
            Request::ShmOpen(name, create, exclusive) => {
                return state
                    .shm_open(t, name, create, exclusive)
                    .unwrap_or_else(|e| Reply::Value(Err(e)));
            }
            Request::OpenFileport(n) => {
                return state
                    .open_fileport(t, n)
                    .unwrap_or_else(|e| Reply::Value(Err(e)));
            }
            Request::Status(n) => {
                let Ok(r) = state.tasks[&t].space.get(n) else {
                    return Reply::Value(Err(INVALID_NAME));
                };
                let Right::Port {
                    object,
                    receive: true,
                    sets,
                    ..
                } = r
                else {
                    return Reply::Value(Err(INVALID_RIGHT));
                };
                let mut words = [0; 10];
                words[0] = (!sets.is_empty()) as u32;
                words[1] = state.ports[object].seqno;
                words[3] = state.ports[object].limit.unwrap_or(5);
                words[4] = state.ports[object].queue.len() as u32;
                words[6] = state.tasks.values().any(|task| {
                    task.stashed().any(|id| id == object)
                        || task
                            .space
                            .names
                            .values()
                            .any(|r| r.object() == Some(*object) && r.counts()[0] > 0)
                }) as u32;
                return Reply::Status(words);
            }
            Request::Semaphore(trap, args) => Reply::Value(self.semaphore(state, t, trap, args)),
            Request::Send(packet, timeout, notify) => {
                Reply::Value(self.send(state, t, packet, timeout, notify))
            }
            Request::Receive(n, size, timeout, options) => self
                .receive(state, t, n, size, timeout, options)
                .unwrap_or_else(|e| Reply::Value(Err(e))),
            _ => {
                let reply = state.simple(t, req);
                state.collect_fileports();
                Reply::Value(reply)
            }
        };
        self.changed.notify_all();
        result
    }
    fn wait<'a>(
        &self,
        state: MutexGuard<'a, State>,
        deadline: Option<Instant>,
    ) -> MutexGuard<'a, State> {
        let deadline = state
            .timers
            .values()
            .flatten()
            .map(|&(at, _)| at)
            .chain(deadline)
            .min();
        let mut state = match deadline {
            None => self.changed.wait(state).unwrap(),
            Some(d) => {
                self.changed
                    .wait_timeout(state, d.saturating_duration_since(Instant::now()))
                    .unwrap()
                    .0
            }
        };
        state.expire_timers();
        state
    }
    fn semaphore(&self, mut state: MutexGuard<State>, t: Id, trap: i32, a: [u32; 4]) -> Kr<u32> {
        let deadline = match trap {
            -38 | -39 => {
                let i = if trap == -38 { 1 } else { 2 };
                if a[i + 1] >= 1_000_000_000 {
                    return Err(INVALID_VALUE);
                }
                Some(Instant::now() + Duration::new(a[i] as u64, a[i + 1]))
            }
            -37..=-33 => None,
            _ => return Err(4),
        };
        // Resolve both before mutation. XNU looks up the signal side first.
        let signal = match trap {
            -39 | -37 => Some(state.sem_id(t, a[1])?),
            -35..=-33 => Some(state.sem_id(t, a[0])?),
            _ => None,
        };
        let wait = if trap <= -36 {
            Some(state.sem_id(t, a[0])?)
        } else {
            None
        };
        let mut acquired = false;
        if let Some(id) = wait {
            let sem = state.sem(id)?;
            if sem.count > 0 {
                sem.count -= 1;
                acquired = true
            }
        }
        let target = if trap == -35 && a[1] != 0 {
            let Right::Port {
                object, sends: 1.., ..
            } = state.tasks[&t].space.get(a[1])?
            else {
                return Err(INVALID_RIGHT);
            };
            Some(
                state
                    .tasks
                    .iter()
                    .find_map(|(&task, entry)| {
                        (entry.space.reserved.get(&0x203) == Some(object)
                            || entry.threads.values().any(|id| id == object))
                        .then_some(task)
                    })
                    .ok_or(4u32)?,
            )
        } else {
            None
        };
        if let Some(id) = signal {
            let sem = state.sem(id)?;
            if trap == -34 {
                sem.ready.extend(sem.waiters.drain(..))
            } else if let Some(target) = target {
                let pos = sem.waiters.iter().position(|&w| w == target).ok_or(14u32)?;
                sem.waiters.remove(pos);
                sem.ready.insert(target);
            } else if let Some(first) = sem.waiters.pop_front() {
                sem.ready.insert(first);
            } else {
                sem.count = sem.count.saturating_add(1)
            }
            self.changed.notify_all();
        }
        let Some(id) = wait else { return Ok(0) };
        if acquired {
            return Ok(0);
        }
        if deadline.is_some_and(|d| Instant::now() >= d) {
            return Err(49);
        }
        state.sem(id)?.waiters.push_back(t);
        loop {
            state = self.wait(state, deadline);
            if !state.tasks.contains_key(&t) {
                return Err(37);
            }
            let sem = state.sem(id)?;
            if sem.ready.remove(&t) {
                return Ok(0);
            }
            if deadline.is_some_and(|d| Instant::now() >= d) {
                sem.waiters.retain(|&x| x != t);
                return Err(49);
            }
        }
    }
}

mod queue;
