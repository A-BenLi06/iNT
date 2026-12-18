use super::*;
use message::{put, word};

const INVALID_DEST: u32 = 0x10000003;
const BAD_HEADER: u32 = 0x10000010;
const BAD_RECEIVER: u32 = 0x10004002;
fn deadline(ms: Option<u32>) -> Option<Instant> {
    ms.map(|n| Instant::now() + Duration::from_millis(n as u64))
}

impl Message {
    pub(super) fn dead_name(sequence: Id, name: u32) -> Self {
        let mut bytes = vec![0; 36];
        put(&mut bytes, 0, 18 << 8);
        put(&mut bytes, 4, 36);
        put(&mut bytes, 20, 72); // MACH_NOTIFY_DEAD_NAME
        bytes[28] = 1; // NDR.int_rep = little endian
        put(&mut bytes, 32, name);
        Self {
            packet: Packet {
                bytes,
                ..Default::default()
            },
            transfers: vec![],
            mappings: vec![],
            sequence,
        }
    }
    pub(super) fn receivers(&self) -> impl Iterator<Item = Id> + '_ {
        self.transfers
            .iter()
            .filter_map(|(_, t)| (t.kind == 16).then_some(t.id))
    }
}
impl State {
    fn ready(&self, t: Id, n: u32) -> Kr<Option<(u32, Id)>> {
        let task = self.tasks.get(&t).ok_or(BAD_RECEIVER)?;
        let names = &task.space.names;
        match names.get(&n) {
            Some(Right::Set) => Ok(names
                .iter()
                .filter_map(|(&member, r)| {
                    let Right::Port {
                        receive: true,
                        object,
                        sets,
                        ..
                    } = r
                    else {
                        return None;
                    };
                    if !sets.contains(&n) {
                        return None;
                    }
                    Some((member, *object, self.ports[object].queue.front()?.sequence))
                })
                .min_by_key(|x| x.2)
                .map(|(member, id, _)| (member, id))),
            Some(Right::Port {
                receive: true,
                object,
                ..
            }) => Ok((!self.ports[object].queue.is_empty()).then_some((n, *object))),
            _ => Err(BAD_RECEIVER),
        }
    }
}

impl Kernel {
    pub(super) fn send(
        &self,
        mut state: MutexGuard<State>,
        t: Id,
        mut packet: Packet,
        timeout: Option<u32>,
    ) -> Kr<u32> {
        let until = deadline(timeout);
        let descriptors = message::descriptors(&packet.bytes)?;
        let mappings = message::open(&packet)?;
        let b = &mut packet.bytes;
        let bits = word(b, 0);
        let dst = word(b, 8);
        let reply = word(b, 12);
        let remote = bits & 255;
        let local = (bits >> 8) & 255;
        if !(17..=21).contains(&remote)
            || word(b, 16) != 0
            || bits & 0xff0000 != 0
            || (reply == 0 && local != 0)
            || (reply != 0 && !(17..=21).contains(&local))
        {
            return Err(BAD_HEADER);
        }
        // Stage every move in a private namespace until the destination has space.
        // On wake, repeat lookup because the port may have died while sleeping.
        loop {
            let mut space = state.tasks.get(&t).ok_or(INVALID_DEST)?.space.clone();
            let dest = space.take(dst, remote).map_err(|_| INVALID_DEST)?;
            let port = state.ports.get(&dest.id).ok_or(INVALID_DEST)?;
            if port.kernel_owner.is_some() {
                return Err(INVALID_DEST);
            }
            if dest.kind != 18 && port.queue.len() >= port.limit.unwrap_or(5) as usize {
                if until.is_some_and(|d| Instant::now() >= d) {
                    return Err(0x10000004);
                }
                state = self.wait(state, until);
                continue;
            }
            let mut transfers = Vec::new();
            let mut new_bits = (bits & 0x80000000) | ((dest.kind as u32) << 8);
            if reply != 0 {
                let right = space.take(reply, local).map_err(|_| 0x10000009u32)?;
                new_bits |= right.kind as u32;
                transfers.push((8, right));
            }
            for &off in &descriptors {
                if b[off + 11] != 0 {
                    continue;
                }
                let source = word(b, off);
                let disposition = b[off + 10] as u32;
                if source == 0 || source == u32::MAX {
                    continue;
                }
                let right = space
                    .take(source, disposition)
                    .map_err(|_| SEND_INVALID_RIGHT)?;
                b[off + 10] = right.kind;
                transfers.push((off, right));
            }
            put(b, 0, new_bits);
            let len = b.len() as u32;
            put(b, 4, len);
            put(b, 8, 0);
            put(b, 12, 0);
            let msg = Message {
                packet,
                transfers,
                mappings,
                sequence: state.serial(),
            };
            for id in msg.receivers() {
                let mut next = Some(dest.id);
                while let Some(ancestor) = next {
                    if ancestor == id {
                        return Err(SEND_INVALID_RIGHT);
                    }
                    next = state.ports[&ancestor].transit;
                }
            }
            for id in msg.receivers() {
                state.ports.get_mut(&id).unwrap().transit = Some(dest.id)
            }
            state.tasks.get_mut(&t).unwrap().space = space;
            state.ports.get_mut(&dest.id).unwrap().queue.push_back(msg);
            return Ok(0);
        }
    }

    pub(super) fn receive(
        &self,
        mut state: MutexGuard<State>,
        t: Id,
        n: u32,
        capacity: u32,
        timeout: Option<u32>,
        large: bool,
    ) -> Kr<Reply> {
        let until = deadline(timeout);
        let (member, id) = loop {
            if let Some(found) = state.ready(t, n)? {
                break found;
            }
            if until.is_some_and(|d| Instant::now() >= d) {
                return Err(0x10004003);
            }
            state = self.wait(state, until)
        };
        let q = &mut state.ports.get_mut(&id).unwrap().queue;
        let size = q.front().unwrap().packet.bytes.len() as u32;
        if size + 8 > capacity {
            if large {
                return Ok(Reply::TooLarge(size));
            }
            let msg = q.pop_front().unwrap();
            state.kill(msg.receivers());
            return Err(0x10004004);
        }
        let Message {
            mut packet,
            transfers,
            mappings,
            ..
        } = q.pop_front().unwrap();
        put(&mut packet.bytes, 12, member);
        for (offset, right) in transfers {
            let name = if let Some(p) = state.ports.get_mut(&right.id) {
                if right.kind == 16 {
                    p.transit = None
                }
                let task = state.tasks.get_mut(&t).unwrap();
                let name = task.space.grant(right);
                let kind = match right.kind {
                    16 => 1,
                    17 => 0,
                    18 => 2,
                    _ => unreachable!(),
                };
                task.grants.push((name, kind));
                name
            } else {
                u32::MAX
            };
            put(&mut packet.bytes, offset, name);
        }
        state.tasks.get_mut(&t).unwrap().pending = mappings;
        Ok(Reply::Message(packet))
    }
}
