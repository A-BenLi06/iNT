//! Single-task Darwin ABI for the ARM64 runner. See XNU bsd/dev/arm/systemcalls.c,
//! osfmk/kern/syscall_sw.c, osfmk/ipc/mach_kernelrpc.c and osfmk/mach/port.h.
use crate::{Cpu, Memory};
use std::collections::{BTreeMap, VecDeque};

const CARRY: u32 = 1 << 29;
const EBADF: u64 = 9;
const EFAULT: u64 = 14;
const EINVAL: u64 = 22;
const ENOSYS: u64 = 78;

const KERN_INVALID_ADDRESS: u32 = 1;
const KERN_NO_SPACE: u32 = 3;
const KERN_INVALID_NAME: u32 = 15;
const KERN_INVALID_RIGHT: u32 = 17;
const KERN_INVALID_VALUE: u32 = 18;
const KERN_NOT_SUPPORTED: u32 = 46;
// XNU osfmk/mach/message.h. This runner handles simple, inline messages only.
const MACH_SEND_MSG: u32 = 1;
const MACH_RCV_MSG: u32 = 2;
const MACH_SEND_TIMEOUT: u32 = 0x10;
const MACH_RCV_TIMEOUT: u32 = 0x100;
const MACH_SEND_INVALID_DATA: u32 = 0x1000_0002;
const MACH_SEND_INVALID_DEST: u32 = 0x1000_0003;
const MACH_SEND_TIMED_OUT: u32 = 0x1000_0004;
const MACH_SEND_MSG_TOO_SMALL: u32 = 0x1000_0008;
const MACH_SEND_TOO_LARGE: u32 = 0x1000_000e;
const MACH_SEND_INVALID_HEADER: u32 = 0x1000_0010;
const MACH_SEND_INVALID_OPTIONS: u32 = 0x1000_0013;
const MACH_RCV_INVALID_NAME: u32 = 0x1000_4002;
const MACH_RCV_TIMED_OUT: u32 = 0x1000_4003;
const MACH_RCV_TOO_LARGE: u32 = 0x1000_4004;
const MACH_RCV_INVALID_DATA: u32 = 0x1000_4008;
const MACH_RCV_INVALID_ARGUMENTS: u32 = 0x1000_4013;
const HEADER_LEN: usize = 24;
const TRAILER_LEN: usize = 8;
const INLINE_LIMIT: usize = 64 * 1024; // WSM's per-message limit.
const QUEUE_LIMIT: usize = 5;
const PORT_SEND: u32 = 17;

const SEND: u32 = 0;
const RECEIVE: u32 = 1;
const PORT_SET: u32 = 3;
const DEAD_NAME: u32 = 4;
const COPY_SEND: u32 = 19;
const MAKE_SEND: u32 = 20;
const TASK_SELF: i32 = -28;

/// Each instance owns one guest namespace and captures its standard streams.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Darwin {
    pub stdout: Vec<u8>,
    pub stderr: Vec<u8>,
    ports: BTreeMap<u32, Entry>,
    last_index: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum Entry {
    Kernel {
        trap: i32,
        sends: u16,
    },
    Receive {
        sends: u16,
        queue: VecDeque<Vec<u8>>,
    },
    PortSet,
    Dead(u16),
}

impl Entry {
    fn receive() -> Self {
        Self::Receive {
            sends: 0,
            queue: VecDeque::new(),
        }
    }

    fn types(&self) -> u32 {
        let rights = match self {
            Self::Kernel { .. } => 1 << SEND,
            Self::Receive { sends, .. } => (1 << RECEIVE) | u32::from(*sends != 0),
            Self::PortSet => 1 << PORT_SET,
            Self::Dead(_) => 1 << DEAD_NAME,
        };
        rights << 16
    }

    // XNU pegs saturated send/dead-name counts until all references are removed.
    fn modify(&mut self, right: u32, delta: i32) -> Result<bool, u32> {
        let erase_on_zero = !matches!(self, Self::Receive { .. });
        let count = match (self, right) {
            (Self::Kernel { sends, .. } | Self::Receive { sends, .. }, SEND) if *sends != 0 => {
                sends
            }
            (Self::Dead(count), DEAD_NAME) => count,
            (entry @ Self::Receive { .. }, RECEIVE) => {
                let Self::Receive { sends, .. } = *entry else {
                    unreachable!()
                };
                return match delta {
                    0 => Ok(false),
                    -1 if sends == 0 => Ok(true),
                    -1 => {
                        *entry = Self::Dead(sends);
                        Ok(false)
                    }
                    _ => Err(KERN_INVALID_VALUE),
                };
            }
            (Self::PortSet, PORT_SET) => {
                return match delta {
                    -1 => Ok(true),
                    0 => Ok(false),
                    _ => Err(KERN_INVALID_VALUE),
                };
            }
            _ => return Err(KERN_INVALID_RIGHT),
        };
        let max = i32::from(u16::MAX);
        if delta < -i32::from(*count) || delta > max {
            return Err(KERN_INVALID_VALUE);
        }
        if *count != u16::MAX || delta == -max {
            *count = (i32::from(*count) + delta).min(max) as u16;
        }
        Ok(erase_on_zero && *count == 0)
    }
}

impl Darwin {
    /// The interpreter or translator has already advanced PC beyond SVC.
    pub fn svc(
        &mut self,
        cpu: &mut Cpu,
        mem: &mut Memory,
        imm: u16,
    ) -> Result<Option<i32>, String> {
        if imm != 0x80 {
            return Err(format!("unsupported SVC #{imm:#x}"));
        }
        let number = cpu.x[16] as i32;
        if number < 0 {
            // Mach traps return a name or kern_return_t in x0 without BSD flags.
            cpu.x[0] = self
                .mach(number, &cpu.x, mem)
                .unwrap_or_else(|kr| kr)
                .into();
            return Ok(None);
        }
        let (code, args) = if cpu.x[16] == 0 {
            (cpu.x[0] as u16, &cpu.x[1..])
        } else {
            (number as u16, &cpu.x[..])
        };
        let result = match code {
            1 => return Ok(Some(args[0] as i32)),
            4 | 397 => self.write(mem, args[0] as i32, args[1], args[2]),
            20 => Ok(100), // Synthetic PID for the initial task.
            _ => Err(ENOSYS),
        };
        cpu.x[1] = 0;
        cpu.x[0] = match result {
            Ok(value) => {
                cpu.nzcv &= !CARRY;
                value
            }
            Err(errno) => {
                cpu.nzcv |= CARRY;
                errno
            }
        };
        Ok(None)
    }

    fn write(&mut self, mem: &Memory, fd: i32, addr: u64, len: u64) -> Result<u64, u64> {
        let output = match fd {
            1 => &mut self.stdout,
            2 => &mut self.stderr,
            _ => return Err(EBADF),
        };
        if len > i32::MAX as u64 {
            return Err(EINVAL);
        }
        if len != 0 {
            output.extend_from_slice(mem.read(addr, len as usize).ok_or(EFAULT)?);
        }
        Ok(len)
    }

    fn allocate(&mut self, entry: Entry) -> Result<u32, u32> {
        // Never recycle a name into an unrelated object during this task's life.
        if self.last_index == 0x00ff_ffff {
            return Err(KERN_NO_SPACE);
        }
        self.last_index += 1;
        let name = (self.last_index << 8) | 3;
        self.ports.insert(name, entry);
        Ok(name)
    }

    fn mach_msg(&mut self, args: &[u64], mem: &mut Memory) -> Result<u32, u32> {
        let options = args[1] as u32;
        let send = options & MACH_SEND_MSG != 0;
        let receive = options & MACH_RCV_MSG != 0;
        let send_timeout = options & MACH_SEND_TIMEOUT != 0;
        let receive_timeout = options & MACH_RCV_TIMEOUT != 0;
        let allowed = MACH_SEND_MSG | MACH_RCV_MSG | MACH_SEND_TIMEOUT | MACH_RCV_TIMEOUT;
        if options & !allowed != 0
            || (!send && !receive)
            || (send_timeout && !send)
            || (receive_timeout && !receive)
            || ((send_timeout || receive_timeout) && args[5] as u32 != 0)
            || args[6] as u32 != 0
        {
            return Err(if send {
                MACH_SEND_INVALID_OPTIONS
            } else {
                MACH_RCV_INVALID_ARGUMENTS
            });
        }
        if send {
            self.send_inline(mem, args[0], args[2] as u32 as usize, send_timeout)?;
        }
        if receive {
            let Some(Entry::Receive { queue, .. }) = self.ports.get_mut(&(args[4] as u32)) else {
                return Err(MACH_RCV_INVALID_NAME);
            };
            let Some(message) = queue.pop_front() else {
                return Err(if receive_timeout {
                    MACH_RCV_TIMED_OUT
                } else {
                    KERN_NOT_SUPPORTED
                });
            };
            // Without MACH_RCV_LARGE an undersized receive consumes the message.
            if (args[3] as u32 as usize) < message.len() {
                return Err(MACH_RCV_TOO_LARGE);
            }
            if !mem.write(args[0], &message) {
                return Err(MACH_RCV_INVALID_DATA);
            }
        }
        Ok(0)
    }

    fn send_inline(
        &mut self,
        mem: &Memory,
        addr: u64,
        size: usize,
        timeout: bool,
    ) -> Result<(), u32> {
        if size < HEADER_LEN || !size.is_multiple_of(4) {
            return Err(MACH_SEND_MSG_TOO_SMALL);
        }
        if size > INLINE_LIMIT {
            return Err(MACH_SEND_TOO_LARGE);
        }
        let bytes = mem.read(addr, size).ok_or(MACH_SEND_INVALID_DATA)?;
        let field = |i: usize| u32::from_le_bytes(bytes[i..i + 4].try_into().unwrap());
        // COPY_SEND only, with neither a reply right nor a voucher. No descriptors.
        if field(0) != COPY_SEND || field(12) != 0 || field(16) != 0 {
            return Err(MACH_SEND_INVALID_HEADER);
        }
        let destination = field(8);
        let Some(Entry::Receive { sends, queue }) = self.ports.get_mut(&destination) else {
            return Err(MACH_SEND_INVALID_DEST);
        };
        if *sends == 0 {
            return Err(MACH_SEND_INVALID_DEST);
        }
        if queue.len() >= QUEUE_LIMIT {
            return Err(if timeout {
                MACH_SEND_TIMED_OUT
            } else {
                KERN_NOT_SUPPORTED
            });
        }
        // The trap's send_size supplies msgh_size. Retain the ID and inline bytes.
        let mut message = Vec::with_capacity(size + TRAILER_LEN);
        for word in [PORT_SEND << 8, size as u32, 0, destination, 0] {
            message.extend_from_slice(&word.to_le_bytes());
        }
        message.extend_from_slice(&bytes[20..]);
        message.extend_from_slice(&0_u32.to_le_bytes());
        message.extend_from_slice(&(TRAILER_LEN as u32).to_le_bytes());
        queue.push_back(message);
        Ok(())
    }

    fn mach(&mut self, trap: i32, args: &[u64], mem: &mut Memory) -> Result<u32, u32> {
        match trap {
            -31 => return self.mach_msg(args, mem),
            -26 => return Ok(self.allocate(Entry::receive()).unwrap_or(0)),
            -29..=-27 => {
                for (&name, entry) in &mut self.ports {
                    if let Entry::Kernel { trap: kind, sends } = entry
                        && *kind == trap
                    {
                        *sends = sends.saturating_add(1);
                        return Ok(name);
                    }
                }
                return Ok(self.allocate(Entry::Kernel { trap, sends: 1 }).unwrap_or(0));
            }
            -16 | -18 | -19 | -21 | -76 => {}
            _ => return Err(KERN_NOT_SUPPORTED),
        }
        let target = args[0] as u32;
        if !matches!(
            self.ports.get(&target),
            Some(Entry::Kernel {
                trap: TASK_SELF,
                ..
            })
        ) {
            return Err(MACH_SEND_INVALID_DEST);
        }
        let name = args[1] as u32;
        let right = args[2] as u32;
        let disposition = args[3] as u32;
        if trap == -16 {
            let entry = match args[1] as u32 {
                RECEIVE => Entry::receive(),
                PORT_SET => Entry::PortSet,
                DEAD_NAME => Entry::Dead(1),
                _ => return Err(KERN_INVALID_VALUE),
            };
            let allocated = self.allocate(entry)?;
            if !mem.write(args[2], &allocated.to_le_bytes()) {
                self.ports.remove(&allocated);
                return Err(KERN_INVALID_ADDRESS);
            }
            return Ok(0);
        }
        if trap == -19 && right > DEAD_NAME {
            return Err(KERN_INVALID_VALUE);
        }
        if matches!(name, 0 | u32::MAX) && (trap == -18 || (trap == -19 && matches!(right, 0 | 2)))
        {
            return Ok(0);
        }
        let entry = self.ports.get_mut(&name).ok_or(KERN_INVALID_NAME)?;
        let remove = match trap {
            -18 => {
                let kind = if matches!(entry, Entry::Dead(_)) {
                    DEAD_NAME
                } else {
                    SEND
                };
                entry.modify(kind, -1)?
            }
            -19 => entry.modify(right, args[3] as i32)?,
            -21 => {
                // Local same-name MAKE_SEND and COPY_SEND only.
                if args[2] as u32 != name {
                    return Err(KERN_NOT_SUPPORTED);
                }
                match (entry, disposition) {
                    (Entry::Receive { sends, .. }, MAKE_SEND) => *sends = sends.saturating_add(1),
                    (port, COPY_SEND) => return port.modify(SEND, 1).map(|_| 0),
                    (_, MAKE_SEND) => return Err(KERN_INVALID_RIGHT),
                    _ => return Err(KERN_NOT_SUPPORTED),
                }
                false
            }
            -76 => {
                if !mem.write(args[2], &entry.types().to_le_bytes()) {
                    return Err(KERN_INVALID_ADDRESS);
                }
                false
            }
            _ => unreachable!(),
        };
        if remove {
            self.ports.remove(&name);
        }
        Ok(0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bsd_direct_indirect_and_exit() {
        let mut d = Darwin::default();
        let mut m = Memory::new(0x1000, 4);
        assert!(m.write(0x1000, b"abc\0"));
        let mut c = Cpu {
            nzcv: 0xf000_0000,
            ..Cpu::default()
        };
        c.x[16] = 4;
        c.x[..3].copy_from_slice(&[1, 0x1000, 4]);
        assert_eq!(d.svc(&mut c, &mut m, 0x80), Ok(None));
        assert_eq!(&c.x[..2], &[4, 0]);
        assert_eq!(c.nzcv, 0xd000_0000);
        assert_eq!(d.stdout, b"abc\0");
        c.x[16] = 0;
        c.x[..4].copy_from_slice(&[397, 2, 0x1001, 2]);
        d.svc(&mut c, &mut m, 0x80).unwrap();
        assert_eq!(d.stderr, b"bc");
        c.x[0] = 20;
        d.svc(&mut c, &mut m, 0x80).unwrap();
        assert_eq!(c.x[0], 100);
        c.x[..2].copy_from_slice(&[1, 42]);
        assert_eq!(d.svc(&mut c, &mut m, 0x80), Ok(Some(42)));
        assert!(d.svc(&mut c, &mut m, 0).is_err());
    }

    #[test]
    fn failed_writes_preserve_output_and_set_only_carry() {
        let mut d = Darwin::default();
        let mut m = Memory::new(0x1000, 8);
        let mut c = Cpu::default();
        for (nr, fd, ptr, len, error) in [
            (4, 0, 0x1000, 4, EBADF),
            (4, 1, 0x1007, 2, EFAULT),
            (4, 1, u64::MAX, 1, EFAULT),
            (4, 2, 0x1000, u64::MAX, EINVAL),
            (999, 1, 0, 1, ENOSYS),
        ] {
            c.nzcv = 1 << 31;
            c.x[16] = nr;
            c.x[..3].copy_from_slice(&[fd, ptr, len]);
            d.svc(&mut c, &mut m, 0x80).unwrap();
            assert_eq!(&c.x[..2], &[error, 0]);
            assert_eq!(c.nzcv, 0xa000_0000);
        }
        assert!(d.stdout.is_empty() && d.stderr.is_empty());
    }

    fn mach(d: &mut Darwin, m: &mut Memory, trap: i32, args: &[u32]) -> u32 {
        let mut c = Cpu {
            nzcv: CARRY,
            ..Cpu::default()
        };
        c.x[16] = trap as u64;
        for (x, a) in c.x.iter_mut().zip(args) {
            *x = (*a).into();
        }
        assert_eq!(d.svc(&mut c, m, 0x80), Ok(None));
        assert_eq!(c.nzcv, CARRY);
        c.x[0].try_into().unwrap()
    }

    fn word(m: &Memory) -> u32 {
        u32::from_le_bytes(m.read(0x1000, 4).unwrap().try_into().unwrap())
    }

    fn message_fixture() -> (Darwin, Memory, u32, u32) {
        let mut d = Darwin::default();
        let mut m = Memory::new(0x1000, 64);
        let task = mach(&mut d, &mut m, -28, &[]);
        let p = mach(&mut d, &mut m, -26, &[]);
        assert_eq!(mach(&mut d, &mut m, -21, &[task, p, p, MAKE_SEND]), 0);
        for (i, value) in [COPY_SEND, 28, p, 0, 0, 123, 456].into_iter().enumerate() {
            assert!(m.write(0x1000 + i as u64 * 4, &value.to_le_bytes()));
        }
        (d, m, task, p)
    }

    #[test]
    fn inline_messages_are_copied_and_received_in_order() {
        let (mut d, mut m, task, p) = message_fixture();
        assert_eq!(mach(&mut d, &mut m, -31, &[0x1000, 1, 28]), 0);
        assert!(m.write(0x1018, &789u32.to_le_bytes()));
        assert_eq!(mach(&mut d, &mut m, -31, &[0x1000, 3, 28, 36, p]), 0);
        let expected: Vec<_> = [17 << 8, 28, 0, p, 0, 123, 456, 0, 8]
            .into_iter()
            .flat_map(u32::to_le_bytes)
            .collect();
        assert_eq!(m.read(0x1000, 36), Some(expected.as_slice()));
        // COPY_SEND leaves a send right. Queued messages survive its release.
        assert_eq!(mach(&mut d, &mut m, -18, &[task, p]), 0);
        let receive = [0x1000, 0x102, 0, 36, p];
        assert_eq!(mach(&mut d, &mut m, -31, &receive), 0);
        assert_eq!(m.read(0x1018, 4).unwrap(), &789u32.to_le_bytes());
        assert_eq!(mach(&mut d, &mut m, -31, &receive), MACH_RCV_TIMED_OUT);
    }

    #[test]
    fn queue_limit_and_receive_destruction() {
        let (mut d, mut m, task, p) = message_fixture();
        let send = [0x1000, 0x11, 28];
        for _ in 0..QUEUE_LIMIT {
            assert_eq!(mach(&mut d, &mut m, -31, &send), 0);
        }
        assert_eq!(mach(&mut d, &mut m, -31, &send), MACH_SEND_TIMED_OUT);
        assert_eq!(
            mach(&mut d, &mut m, -31, &[0x1000, 2, 0, 28, p]),
            MACH_RCV_TOO_LARGE
        );
        assert_eq!(mach(&mut d, &mut m, -31, &send), 0);
        assert_eq!(mach(&mut d, &mut m, -19, &[task, p, RECEIVE, u32::MAX]), 0);
        assert_eq!(d.ports.get(&p), Some(&Entry::Dead(1)));
        assert_eq!(mach(&mut d, &mut m, -31, &send), MACH_SEND_INVALID_DEST);
        assert_eq!(
            mach(&mut d, &mut m, -31, &[0x1000, 2, 0, 36, p]),
            MACH_RCV_INVALID_NAME
        );
    }

    #[test]
    fn unsupported_messages_do_not_enter_queue() {
        let (mut d, mut m, task, p) = message_fixture();
        for (args, expected) in [
            ([0x1000, 1, 20], MACH_SEND_MSG_TOO_SMALL),
            ([0x1000, 1, 25], MACH_SEND_MSG_TOO_SMALL),
            ([0x1000, 1, 65540], MACH_SEND_TOO_LARGE),
            ([0x1000, 0x81, 28], MACH_SEND_INVALID_OPTIONS),
            ([0x1010, 1, 64], MACH_SEND_INVALID_DATA),
        ] {
            assert_eq!(mach(&mut d, &mut m, -31, &args), expected);
        }
        let send = [0x1000, 1, 28];
        for (addr, value, old) in [
            (0x1000, 0x80000013, COPY_SEND),
            (0x100c, p, 0),
            (0x1010, p, 0),
        ] {
            assert!(m.write(addr, &value.to_le_bytes()));
            assert_eq!(mach(&mut d, &mut m, -31, &send), MACH_SEND_INVALID_HEADER);
            assert!(m.write(addr, &old.to_le_bytes()));
        }
        assert_eq!(mach(&mut d, &mut m, -18, &[task, p]), 0);
        assert_eq!(mach(&mut d, &mut m, -31, &send), MACH_SEND_INVALID_DEST);
        assert_eq!(
            mach(&mut d, &mut m, -31, &[0x1000, 0x102, 0, 36, p]),
            MACH_RCV_TIMED_OUT
        );
    }

    #[test]
    fn self_ports_coalesce_until_last_send_reference() {
        let mut d = Darwin::default();
        let mut m = Memory::new(0x1000, 4);
        let task = mach(&mut d, &mut m, -28, &[]);
        let thread = mach(&mut d, &mut m, -27, &[]);
        assert_ne!(thread, task);
        assert_eq!(mach(&mut d, &mut m, -27, &[]), thread);
        let host = mach(&mut d, &mut m, -29, &[]);
        assert_ne!(host, thread);
        assert_eq!(
            mach(&mut d, &mut m, -18, &[host, thread]),
            MACH_SEND_INVALID_DEST
        );
        for _ in 0..2 {
            assert_eq!(mach(&mut d, &mut m, -18, &[task, thread]), 0);
        }
        assert_eq!(
            mach(&mut d, &mut m, -18, &[task, thread]),
            KERN_INVALID_NAME
        );
        assert_ne!(mach(&mut d, &mut m, -27, &[]), thread);
        assert_ne!(
            mach(&mut d, &mut m, -26, &[]),
            mach(&mut d, &mut m, -26, &[])
        );
    }

    #[test]
    fn send_rights_become_dead_names_on_receive_destruction() {
        let mut d = Darwin::default();
        let mut m = Memory::new(0x1000, 4);
        let task = mach(&mut d, &mut m, -28, &[]);
        assert_eq!(mach(&mut d, &mut m, -16, &[task, RECEIVE, 0x1000]), 0);
        let p = word(&m);
        assert_eq!(mach(&mut d, &mut m, -18, &[task, p]), KERN_INVALID_RIGHT);
        for disp in [MAKE_SEND, COPY_SEND] {
            assert_eq!(mach(&mut d, &mut m, -21, &[task, p, p, disp]), 0);
        }
        assert_eq!(mach(&mut d, &mut m, -76, &[task, p, 0x1000]), 0);
        assert_eq!(word(&m), 0x30000);
        assert_eq!(
            mach(&mut d, &mut m, -19, &[task, p, SEND, (-3_i32) as u32]),
            KERN_INVALID_VALUE
        );
        assert_eq!(mach(&mut d, &mut m, -19, &[task, p, RECEIVE, u32::MAX]), 0);
        assert_eq!(mach(&mut d, &mut m, -76, &[task, p, 0x1000]), 0);
        assert_eq!(word(&m), 0x100000);
        for _ in 0..2 {
            assert_eq!(mach(&mut d, &mut m, -18, &[task, p]), 0);
        }
        assert_eq!(
            mach(&mut d, &mut m, -76, &[task, p, 0x1000]),
            KERN_INVALID_NAME
        );
    }

    #[test]
    fn rejected_allocations_leave_no_live_right() {
        let mut d = Darwin::default();
        let mut m = Memory::new(0x1000, 4);
        let task = mach(&mut d, &mut m, -28, &[]);
        assert_eq!(
            mach(&mut d, &mut m, -16, &[task, SEND, 0x1000]),
            KERN_INVALID_VALUE
        );
        assert_eq!(
            mach(&mut d, &mut m, -16, &[task, RECEIVE, 0x1001]),
            KERN_INVALID_ADDRESS
        );
        assert_eq!(d.ports.len(), 1);
        assert_eq!(word(&m), 0);
        assert_eq!(mach(&mut d, &mut m, -16, &[task, PORT_SET, 0x1000]), 0);
        let set = word(&m);
        assert_eq!(
            mach(&mut d, &mut m, -19, &[task, set, PORT_SET, u32::MAX]),
            0
        );
        assert_eq!(d.ports.len(), 1);
    }
}
