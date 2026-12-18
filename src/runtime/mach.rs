//! ARM64 Mach traps and MIG request/reply layouts. The fast traps and the
//! corresponding MIG routines always operate on the same session objects.
use super::*;

const MACH_NOTIFY_SEND_POSSIBLE: u32 = 66;
const MACH_NOTIFY_PORT_DESTROYED: u32 = 69;
const MACH_NOTIFY_DEAD_NAME: u32 = 72;
const MACH_SEND_INVALID_DEST: u32 = 0x1000_0003;
const MACH_SEND_INVALID_RIGHT: u32 = 0x1000_000a;
const MACH_PORT_RECEIVE_STATUS: u32 = 2;
const MACH_PORT_LIMITS_INFO: u32 = 1;

fn word(buf: &[u8], n: usize) -> u32 {
    u32::from_le_bytes(buf[n..n + 4].try_into().unwrap())
}

fn wide(buf: &[u8], n: usize) -> u64 {
    u64::from_le_bytes(buf[n..n + 8].try_into().unwrap())
}

impl DarwinProcess {
    fn port_attributes(&mut self, name: u32, flavor: u32, capacity: u32) -> Result<Vec<u32>, u32> {
        let status = self.ipc.status(name)?;
        match flavor {
            MACH_PORT_RECEIVE_STATUS if capacity >= 10 => Ok(status.to_vec()),
            MACH_PORT_LIMITS_INFO if capacity >= 1 => Ok(vec![status[3]]),
            _ => Err(KERN_INVALID_ARGUMENT as u32),
        }
    }

    fn new_port(
        &mut self,
        right: u32,
        flags: u32,
        limit: u32,
        context: u64,
        ptr: u64,
    ) -> Result<u32, u32> {
        let port = self.ipc.allocate(right)?;
        let mut kr = 0;
        if flags & 2 != 0 {
            // MPO_QLIMIT
            kr = self.ipc.set_qlimit(port, limit);
        }
        if kr == 0 && flags & 0x10 != 0 {
            // MPO_INSERT_SEND_RIGHT
            kr = self.ipc.insert(port, port, 20);
        }
        // MPO_CONTEXT_AS_GUARD | MPO_STRICT
        let strict = flags & 0x21 == 0x21;
        if kr == 0 && (context != 0 || strict) {
            kr = self.ipc.set_context(port, context, strict);
        }
        if kr == 0 && !self.vm.write_u32(ptr, port) {
            kr = KERN_INVALID_ADDRESS as u32;
        }
        if kr != 0 {
            self.ipc.destroy(port);
        }
        Ok(kr)
    }

    pub(super) fn port_trap(&mut self, trap: i32) -> Result<u32, u32> {
        let x = self.ctx.x;
        let name = x[1] as u32;
        let arg = x[2] as u32;
        let invalid_addr = KERN_INVALID_ADDRESS as u32;
        if trap == -70 {
            // host_create_mach_voucher still has no voucher payload.
            return self.new_port(1, 0x10, 0, 0, x[3]);
        }
        if x[0] as u32 != MACH_PORT_TASK_SELF || self.ipc.refs(MACH_PORT_TASK_SELF, 0)? == 0 {
            return Err(KERN_INVALID_ARGUMENT as u32);
        }
        match trap {
            -16 => self.new_port(name, 0, 0, 0, x[2]),
            -18 => Ok(self.ipc.deallocate(name)),
            -19 => Ok(self.ipc.modify(name, arg, x[3] as i32)),
            -20 | -22 | -23 => Ok(self.ipc.member(name, arg, trap)),
            -21 => Ok(self.ipc.insert(name, arg, x[3] as u32)),
            -24 => {
                let mut opts = [0u8; 8];
                if !self.vm.guest_read_bytes(x[1], &mut opts) {
                    return Err(invalid_addr);
                }
                self.new_port(1, word(&opts, 0), word(&opts, 4), x[2], x[3])
            }
            -25 => {
                let delta = arg as i32;
                if self.ipc.refs(name, 1)? == 0 {
                    return Err(17);
                }
                if delta != 0 {
                    let kr = self.ipc.modify(name, 0, delta);
                    if kr != 0 {
                        return Err(kr);
                    }
                }
                Ok(self.ipc.modify(name, 1, -1))
            }
            -40 => {
                let mut capacity = [0; 4];
                if !self.vm.guest_read_bytes(x[4], &mut capacity) {
                    return Err(invalid_addr);
                }
                let status = self.port_attributes(name, arg, u32::from_le_bytes(capacity))?;
                let data: Vec<_> = status.iter().flat_map(|v| v.to_le_bytes()).collect();
                if !self.vm.guest_write_bytes(x[3], &data)
                    || !self.vm.write_u32(x[4], status.len() as u32)
                {
                    return Err(invalid_addr);
                }
                Ok(0)
            }
            -76 => {
                let kind = self.ipc.port_type(name)?;
                self.vm
                    .write_u32(x[2], kind)
                    .then_some(0)
                    .ok_or(invalid_addr)
            }
            -77 => {
                let previous =
                    self.request_notification(name, arg, x[3] as u32, x[4] as u32, x[5] as u32)?;
                self.vm
                    .write_u32(x[6], previous)
                    .then_some(0)
                    .ok_or(invalid_addr)
            }
            _ => Err(KERN_INVALID_ARGUMENT as u32),
        }
    }

    fn request_notification(
        &mut self,
        name: u32,
        id: u32,
        sync: u32,
        notify: u32,
        disposition: u32,
    ) -> Result<u32, u32> {
        match id {
            MACH_NOTIFY_SEND_POSSIBLE => {
                self.ipc
                    .notify_send_possible(name, notify, disposition, sync != 0)
            }
            MACH_NOTIFY_PORT_DESTROYED => {
                self.ipc
                    .notify_port_destroyed(name, notify, disposition, sync)
            }
            MACH_NOTIFY_DEAD_NAME => {
                self.ipc
                    .notify_dead_name(name, notify, disposition, sync != 0)
            }
            _ => Err(KERN_INVALID_ARGUMENT as u32),
        }
    }

    pub(super) fn message_trap(&mut self, trap: i32) -> u32 {
        let x = self.ctx.x;
        let data = x[0];
        let (options, send_size, recv_size, recv_name, timeout) = if trap == -47 {
            (
                x[1],
                (x[2] >> 32) as u32,
                x[6] as u32,
                (x[5] >> 32) as u32,
                x[7] as u32,
            )
        } else {
            (
                x[1] & 0xffff_ffff,
                x[2] as u32,
                x[3] as u32,
                x[4] as u32,
                x[5] as u32,
            )
        };
        let (send, send_size, recv, recv_size) = if options & MACH64_MSG_VECTOR != 0 {
            // The first mach_msg_vector_t contains the message and optional
            // receive buffer. A zero receive address reuses msgv_data.
            let mut v = [0; 24];
            if !self.vm.guest_read_bytes(data, &mut v) {
                return MACH_SEND_INVALID_DATA as u32;
            }
            let send = wide(&v, 0);
            let recv = wide(&v, 8);
            (
                send,
                word(&v, 16),
                if recv != 0 { recv } else { send },
                word(&v, 20),
            )
        } else {
            (
                data,
                send_size,
                if trap == -32 && x[7] != 0 { x[7] } else { data },
                recv_size,
            )
        };
        // A user message may have the very same ID as a kernel RPC. Only
        // dispatch requests addressed to a live kernel send right here.
        if options & 1 != 0 && send_size >= 24 {
            let mut header = [0; 24];
            if !self.vm.guest_read_bytes(send, &mut header) {
                return MACH_SEND_INVALID_DATA as u32;
            }
            let port = word(&header, 8);
            let id = word(&header, 20);
            if matches!(
                port,
                MACH_PORT_TASK_SELF
                    | MACH_PORT_THREAD_SELF
                    | MACH_PORT_HOST_SELF
                    | MACH_PORT_CLOCK_REALTIME
                    | MACH_PORT_CLOCK_CALENDAR
            ) || (id == 3405 && self.ipc.task_pid(port).is_ok())
                || (matches!(id, 617200..=617206) && self.ipc.is_semaphore(port))
            {
                if self.ipc.refs(port, 0).unwrap_or(0) == 0 {
                    return MACH_SEND_INVALID_DEST;
                }
                if !matches!(header[0], 17 | 19) {
                    return MACH_SEND_INVALID_RIGHT;
                }
                return self.dispatch_mig_rpc(send, send_size, recv, recv_size, options) as u32;
            }
        }
        // Bound blocking calls while a sibling can still generate the message
        // or make room on the destination port. A completed send must never
        // be replayed after a receive timeout.
        let poll = self.has_pending_threads() || self.mach_wait_pending();
        let result = self.ipc.mach_msg(
            &mut self.vm,
            send,
            send_size,
            recv,
            recv_size,
            recv_name,
            if poll { options | 0x110 } else { options },
            if poll { 0 } else { timeout },
        );
        if self.trace_syscalls {
            eprintln!(
                "[wsm] msg pid={} opts={options:x} id={:x} dest={:x} recv={recv_name:x} size={send_size}/{recv_size} -> {result:x}",
                self.ipc.pid(),
                x[4] >> 32,
                x[3] as u32
            );
        }
        if poll {
            let timeout_flag = match result {
                0x10000004 => 0x10,
                0x10004003 => 0x100,
                _ => 0,
            };
            let deadline = (options & timeout_flag != 0)
                .then(|| std::time::Duration::from_millis(timeout as u64));
            if timeout_flag != 0 && self.poll_mach_wait(deadline) {
                if timeout_flag == 0x100 {
                    self.ctx.x[1] &= !1;
                }
                self.yield_wait();
                return 0;
            }
        }
        result
    }
}

// Mach MIG uses 4-byte packing even when addresses and offsets are 64-bit.
// Every accepted request must include all fields used by its handler.
fn request_size(id: u32) -> usize {
    match id {
        206 | 415 | 3201 | 3204..=3206 | 3409 => 36,
        200 | 3207 | 3212 | 3226 | 3227 | 3405 | 3418 | 3419 | 617203..=617205 => 40,
        3208 | 3217 => 44,
        3218 | 3802 | 4801 => 48,
        3410 | 3214 | 3242 | 3801 | 4800 => 52,
        3803 | 4802 | 617206 => 56,
        3213 => 60,
        3403 => 64,
        3812 | 3826 | 4811 => 100,
        3814 | 4813 => 92,
        _ => 24,
    }
}

enum Reply {
    Code(u32),
    Value(u32),
    Time(u32, u32),
    Info(Vec<u32>),
    Address(u64),
    Remap(u64, u32, u32),
    Port(u32, u8),
    Ports([u32; 3]),
    NoExceptionHandlers,
}

impl Reply {
    fn encode(self, id: u32, local: u32) -> Vec<u8> {
        let mut data = Vec::with_capacity(88);
        let mut bits = 18 << 8; // received send-once reply, local disposition
        if matches!(
            self,
            Reply::Port(..) | Reply::Ports(_) | Reply::NoExceptionHandlers
        ) {
            bits |= MACH_MSGH_BITS_COMPLEX;
        }
        for w in [bits, 0, 0, local, 0, id.wrapping_add(100)] {
            data.extend_from_slice(&w.to_le_bytes());
        }
        if let Self::NoExceptionHandlers = self {
            // MIG uses a fixed array of 32 exception-handler descriptors even
            // when no mask is installed. The three inline arrays share a count.
            data.extend_from_slice(&32u32.to_le_bytes());
            for _ in 0..32 {
                data.extend_from_slice(&[0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 17, 0]);
            }
            data.extend_from_slice(&[0, 0, 0, 0, 1, 0, 0, 0]);
            data.extend_from_slice(&0u32.to_le_bytes());
        } else if let Self::Ports(ports) = self {
            data.extend_from_slice(&3u32.to_le_bytes());
            for name in ports {
                data.extend_from_slice(&name.to_le_bytes());
                data.extend_from_slice(&[0, 0, 0, 0, 0, 0, 17, 0]);
            }
        } else if let Self::Port(name, disposition) = self {
            data.extend_from_slice(&1u32.to_le_bytes());
            data.extend_from_slice(&name.to_le_bytes());
            data.extend_from_slice(&[0, 0, 0, 0, 0, 0, disposition, MACH_MSG_PORT_DESCRIPTOR]);
        } else {
            // NDR_record (little endian), followed by kern_return_t.
            data.extend_from_slice(&[0, 0, 0, 0, 1, 0, 0, 0]);
            let kr = if let Self::Code(kr) = self { kr } else { 0 };
            data.extend_from_slice(&kr.to_le_bytes());
            match self {
                Self::Value(v) => data.extend_from_slice(&v.to_le_bytes()),
                Self::Time(sec, nsec) => {
                    data.extend_from_slice(&sec.to_le_bytes());
                    data.extend_from_slice(&nsec.to_le_bytes());
                }
                Self::Info(values) => {
                    data.extend_from_slice(&(values.len() as u32).to_le_bytes());
                    data.extend(values.into_iter().flat_map(u32::to_le_bytes));
                }
                Self::Address(addr) => data.extend_from_slice(&addr.to_le_bytes()),
                Self::Remap(addr, cur, max) => {
                    data.extend_from_slice(&addr.to_le_bytes());
                    data.extend_from_slice(&cur.to_le_bytes());
                    data.extend_from_slice(&max.to_le_bytes());
                }
                _ => (),
            }
        }
        let len = data.len() as u32;
        data[4..8].copy_from_slice(&len.to_le_bytes());
        data
    }
}

impl DarwinProcess {
    /// Dispatch a synchronous kernel request. The caller of this helper
    /// selects the kernel endpoint. The SVC path checks the send right first.
    pub fn dispatch_mig_rpc(
        &mut self,
        send_addr: u64,
        send_size: u32,
        rcv_addr: u64,
        rcv_size: u32,
        option64: u64,
    ) -> i32 {
        let mut request = [0u8; 100];
        if send_size < 24 || send_size & 3 != 0 {
            return MACH_SEND_MSG_TOO_SMALL;
        }
        if !self.vm.guest_read_bytes(send_addr, &mut request[..24]) {
            return MACH_SEND_INVALID_DATA;
        }
        let id = word(&request, 20);
        let required = request_size(id);
        if (send_size as usize) < required {
            return MACH_SEND_MSG_TOO_SMALL;
        }
        if required > 24
            && !self
                .vm
                .guest_read_bytes(send_addr + 24, &mut request[24..required])
        {
            return MACH_SEND_INVALID_DATA;
        }
        if self.trace_syscalls {
            eprintln!(
                "[wsm] MIG RPC id={id} send={send_addr:#x} rcv={rcv_addr:#x} rcv_size={rcv_size}"
            );
        }

        let reply = match self.mig_call(&request, id) {
            // A bad transferred send right fails during message copyin, before
            // the MIG server sees the request (notably repeated sem_destroy).
            Err(MACH_SEND_INVALID_RIGHT) | Ok(Reply::Code(MACH_SEND_INVALID_RIGHT)) => {
                return MACH_SEND_INVALID_RIGHT as i32;
            }
            Ok(r) => r,
            Err(kr) => Reply::Code(kr),
        };
        if option64 & 3 == 1 {
            return 0;
        }
        let mut bytes = reply.encode(id, word(&request, 12));
        if bytes.len() > rcv_size as usize {
            return MACH_RCV_TOO_LARGE;
        }
        // The trailer is not part of msgh_size.
        let trailer = crate::ipc::trailer(option64 as u32, 0, 0, 0);
        if bytes.len() + trailer.len() <= rcv_size as usize {
            bytes.extend(trailer);
        }
        if !self.vm.guest_write_bytes(rcv_addr, &bytes) {
            return MACH_RCV_INVALID_DATA;
        }
        0
    }

    fn mig_call(&mut self, request: &[u8], id: u32) -> Result<Reply, u32> {
        use Reply::*;
        let w = |n| word(request, n);
        let d = |n| wide(request, n);
        let port = w(8);
        let invalid = KERN_INVALID_ARGUMENT as u32;
        let unknown = MIG_BAD_ID as u32;
        // Direct dispatch accepts an implicit destination. The trap path
        // only calls this routine after resolving a non-null send right.
        if port != 0 {
            let valid = match id {
                200..=299 | 400..=499 => port == MACH_PORT_HOST_SELF,
                1000 => matches!(port, MACH_PORT_CLOCK_REALTIME | MACH_PORT_CLOCK_CALENDAR),
                617200..=617206 => self.ipc.is_semaphore(port),
                3405 if w(32) == 15 => self.ipc.task_pid(port).is_ok(),
                _ => port == MACH_PORT_TASK_SELF,
            };
            if !valid {
                return Err(unknown);
            }
            if matches!(
                id,
                3213 | 3214 | 3419 | 3812 | 3814 | 3826 | 4811 | 4813 | 617203 | 617205 | 617206
            ) && (w(0) & MACH_MSGH_BITS_COMPLEX == 0
                || w(24) != 1
                || request[39] != MACH_MSG_PORT_DESCRIPTOR)
            {
                return Err((-304i32) as u32); // MIG_BAD_ARGUMENTS
            }
        }
        if matches!(id, 3403 | 3410) {
            let count = if id == 3403 { 3 } else { 1 };
            if w(0) & MACH_MSGH_BITS_COMPLEX == 0
                || w(24) != count
                || (0..count as usize).any(|i| {
                    let at = 28 + i * 12;
                    request[at + 10] != 19 || request[at + 11] != MACH_MSG_PORT_DESCRIPTOR
                })
            {
                return Err((-304i32) as u32); // MIG_BAD_ARGUMENTS
            }
        }
        let counted = |v: Vec<u32>| {
            if w(36) as usize >= v.len() {
                Ok(Info(v))
            } else {
                Err(invalid)
            }
        };
        match id {
            // host_info(HOST_BASIC_INFO), host_page_size, host_get_clock_service.
            200 if w(32) == 1 => {
                counted(vec![1, 1, 0x8000_0000, 0x0100_000c, 2, 1, 1, 1, 1, 1, 0, 2])
            }
            // HOST_PRIORITY_INFO, in the order defined by XNU host_info.h.
            200 if w(32) == 5 => counted(vec![80, 80, 64, 31, 0, 0, 0, 79]),
            200 => Err(invalid),
            202 => Ok(Value(GUEST_PAGE_SIZE as u32)),
            206 => {
                let clock = match w(32) {
                    0 => MACH_PORT_CLOCK_REALTIME,
                    1 => MACH_PORT_CLOCK_CALENDAR,
                    _ => return Err(invalid),
                };
                Ok(Port(self.ipc.self_port(clock)?, MACH_MSG_TYPE_MOVE_SEND))
            }
            415 => Ok(NoExceptionHandlers),
            1000 if port == MACH_PORT_CLOCK_CALENDAR => {
                let (sec, usec) = self.clock.wall_time_sec_usec();
                Ok(Time(sec as u32, usec as u32 * 1000))
            }
            1000 => {
                let ticks = self.clock.now_ticks_24mhz();
                Ok(Time(
                    (ticks / 24_000_000) as u32,
                    ((ticks % 24_000_000) * 125 / 3) as u32,
                ))
            }
            3201 => self.ipc.port_type(w(32)).map(Value),
            3204 => self.ipc.allocate(w(32)).map(Value),
            3205 => Ok(Code(self.ipc.destroy(w(32)))),
            3206 => Ok(Code(self.ipc.deallocate(w(32)))),
            3207 => self.ipc.refs(w(32), w(36)).map(Value),
            3208 => Ok(Code(self.ipc.modify(w(32), w(36), w(40) as i32))),
            3212 | 3226 | 3227 => {
                let trap = match id {
                    3212 => -20,
                    3226 => -22,
                    _ => -23,
                };
                Ok(Code(self.ipc.member(w(32), w(36), trap)))
            }
            3213 => self
                .request_notification(w(48), w(52), w(56), w(28), request[38] as u32)
                .map(|p| Port(p, 18)),
            3214 => Ok(Code(self.ipc.insert(w(48), w(28), request[38] as u32))),
            3217 => self.port_attributes(w(32), w(36), w(40)).map(Info),
            // mach_port_assert_attributes(MACH_PORT_GUARD_INFO)
            3242 if w(36) == 8 && w(40) == 2 => Ok(Code(self.ipc.assert_guard(w(32), d(44)))),
            3242 => Err(invalid),
            3218 if w(36) == MACH_PORT_LIMITS_INFO && w(40) == 1 => {
                Ok(Code(self.ipc.set_qlimit(w(32), w(44))))
            }
            3218 => Err(invalid),
            3403 => Ok(Code(self.ipc.register_ports([w(28), w(40), w(52)]))),
            3404 => Ok(Ports([
                self.ipc.registered_port(0)?,
                self.ipc.registered_port(1)?,
                self.ipc.registered_port(2)?,
            ])),
            3405 => match w(32) {
                17 => {
                    let addr = self.loaded.dyld_all_image_infos;
                    counted(vec![addr as u32, (addr >> 32) as u32, 0x100, 0, 1])
                }
                15 => {
                    let pid = if port == 0 {
                        self.ipc.pid()
                    } else {
                        self.ipc.task_pid(port)?
                    };
                    counted(crate::ipc::audit_token(pid).to_vec())
                }
                _ => Err(invalid),
            },
            3409 => Ok(Port(self.ipc.special_port(w(32))?, MACH_MSG_TYPE_MOVE_SEND)),
            3410 => Ok(Code(self.ipc.set_special_port(w(48), w(28))?)),
            3418 => self
                .ipc
                .semaphore_create(w(32) as i32, w(36) as i32)
                .map(|sem| Port(sem, MACH_MSG_TYPE_MOVE_SEND)),
            3419 => Ok(Code(self.ipc.semaphore_destroy(w(28)))),
            617200..=617206 => {
                let trap = [-33, -34, -36, -35, -38, -37, -39][(id - 617200) as usize];
                let args = match id {
                    617204 => [port, w(32), w(36), 0],
                    617206 => [port, w(28), w(48), w(52)],
                    _ => [port, w(28), 0, 0],
                };
                Ok(Code(self.ipc.semaphore(trap, &args.map(u64::from))))
            }
            // Phase 2 startup acknowledgements.
            3413 | 3414 | 3420 | 3444 | 8000 | 8001 => Ok(Code(0)),
            // XNU vm_map.defs (3800 = vm_region) and mach_vm.defs.
            3801 | 4800 => self
                .mach_vm_map(d(32), d(40), 0, w(48), PROT_READ | PROT_WRITE, VM_PROT_ALL)
                .map(Address)
                .map_err(|kr| kr as u32),
            3802 | 4801 => {
                self.vm.unmap(d(32), d(40));
                Ok(Code(0))
            }
            3803 | 4802 => self
                .vm
                .protect_with_maximum(d(32), d(40), w(52), w(48) != 0)
                .map(|_| Code(0))
                .map_err(|kr| kr as u32),
            3812 | 3826 | 4811 => {
                // A null memory object requests an anonymous mapping.
                if w(28) != MACH_PORT_NULL {
                    return Err(invalid);
                }
                self.mach_vm_map(d(48), d(56), d(64), w(72), w(88), w(92))
                    .map(Address)
                    .map_err(|kr| kr as u32)
            }
            3814 | 4813 => {
                if w(28) != MACH_PORT_TASK_SELF || d(56) == 0 {
                    return Err(invalid);
                }
                let hint = d(48);
                let size = d(56);
                let mask = d(64);
                let flags = w(72);
                let src = align_down_16k(d(76));
                let addr = if flags & VM_FLAGS_ANYWHERE != 0 {
                    self.vm
                        .find_free_range_aligned(size, hint, mask, false)
                        .ok_or(KERN_NO_SPACE as u32)?
                } else {
                    let base = align_down_16k(hint);
                    if base & mask != 0
                        || (flags & VM_FLAGS_OVERWRITE == 0 && !self.vm.is_range_free(base, size))
                    {
                        return Err(KERN_NO_SPACE as u32);
                    }
                    base
                };
                let (cur, max) = self
                    .vm
                    .remap(src, addr, size, w(84) != 0)
                    .map_err(|kr| kr as u32)?;
                Ok(Remap(addr, cur, max))
            }
            _ => Err(unknown),
        }
    }
}
