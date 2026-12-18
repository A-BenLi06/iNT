use super::*;
use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::sync::{Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant};

type Id = u64;

#[derive(Default)]
pub(crate) struct Kernel {
    state: Mutex<State>,
    changed: Condvar,
}
#[derive(Default)]
struct State {
    next_task: Id,
    next_id: Id,
    tasks: BTreeMap<Id, Task>,
    ports: BTreeMap<Id, Port>,
    services: BTreeMap<String, Id>,
}
#[derive(Default)]
struct Task {
    space: Space,
    // Keep the section alive until the receiver has opened its own view.
    pending: Vec<SharedMapping>,
    // Rights copied out for the current message, in case guest copyout faults.
    grants: Vec<(u32, u32)>,
}
#[derive(Clone, Default)]
struct Space {
    next: u32,
    names: BTreeMap<u32, Right>,
    notifications: BTreeMap<u32, Id>,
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

#[derive(Default)]
struct Port {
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
    fn notify(&mut self, n: u32, notify: u32, d: u32) -> Kr<u32> {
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
            self.notifications.insert(n, t.id)
        };
        Ok(old.map_or(0, |id| self.grant(Transfer { id, kind: 18 })))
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
                s.notifications.retain(|_, target| *target != id);
                s.names.retain(|&n, r| {
                    if r.object() != Some(id) {
                        return true;
                    }
                    let mut refs = match r {
                        Right::Port { sends, .. } => *sends,
                        _ => 1,
                    };
                    if let Some(target) = s.notifications.remove(&n) {
                        notices.push((target, n));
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
    fn simple(&mut self, t: Id, req: Request) -> Kr<u32> {
        let s = self.space(t);
        match req {
            Request::Pid => Ok(t as u32),
            Request::SelfPort(name) => {
                let id = *s.reserved.get(&name).ok_or(INVALID_NAME)?;
                Ok(s.grant(Transfer { id, kind: 17 }))
            }
            Request::IsSemaphore(n) => Ok(self.sem_id(t, n).is_ok() as u32),
            Request::Limit(n, limit) => {
                if limit > 1024 {
                    return Err(4);
                }
                let id = s.get(n)?.receiver()?;
                self.ports.get_mut(&id).unwrap().limit = Some(limit);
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
            Request::Notify(n, target, d, immediate) => {
                if let Right::Dead(count) = *s.get(n)? {
                    if !immediate || target == 0 || !matches!(d, 18 | 21) {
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
                s.notify(n, target, d)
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
        let mut state = self.state.lock().unwrap();
        let t = state.next_task + 100;
        state.next_task += 1;
        let mut task = Task::default();
        for name in [0x103, 0x203, 0x303, 0x403, 0x503] {
            let id = state.port(Port {
                kernel_owner: Some(t),
                ..Default::default()
            });
            task.space.reserved.insert(name, id);
            task.space.grant(Transfer { id, kind: 17 });
        }
        task.space.next = 0x1003;
        state.tasks.insert(t, task);
        t
    }
    pub(crate) fn detach(&self, t: Id) {
        let mut state = self.state.lock().unwrap();
        if let Some(task) = state.tasks.remove(&t) {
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
            self.changed.notify_all();
        }
    }
    pub(crate) fn dispatch(&self, t: Id, req: Request) -> Reply {
        let mut state = self.state.lock().unwrap();
        if !state.tasks.contains_key(&t) {
            return Reply::Value(Err(INVALID_NAME));
        }
        let result = match req {
            Request::Stats => return Reply::Stats(state.stats()),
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
                words[3] = state.ports[object].limit.unwrap_or(5);
                words[4] = state.ports[object].queue.len() as u32;
                words[6] = state.tasks.values().any(|task| {
                    task.space
                        .names
                        .values()
                        .any(|r| r.object() == Some(*object) && r.counts()[0] > 0)
                }) as u32;
                return Reply::Status(words);
            }
            Request::Semaphore(trap, args) => Reply::Value(self.semaphore(state, t, trap, args)),
            Request::Send(packet, timeout) => Reply::Value(self.send(state, t, packet, timeout)),
            Request::Receive(n, size, timeout, large) => self
                .receive(state, t, n, size, timeout, large)
                .unwrap_or_else(|e| Reply::Value(Err(e))),
            _ => Reply::Value(state.simple(t, req)),
        };
        self.changed.notify_all();
        result
    }
    fn wait<'a>(
        &self,
        state: MutexGuard<'a, State>,
        deadline: Option<Instant>,
    ) -> MutexGuard<'a, State> {
        match deadline {
            None => self.changed.wait(state).unwrap(),
            Some(d) => {
                self.changed
                    .wait_timeout(state, d.saturating_duration_since(Instant::now()))
                    .unwrap()
                    .0
            }
        }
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
                        (entry.space.reserved.get(&0x203) == Some(object)).then_some(task)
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
