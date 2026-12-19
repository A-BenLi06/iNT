//! PF_SYSTEM / SYSPROTO_EVENT subscriptions. The guest has a fixed network
//! topology, so there are no link changes to enqueue or signal via EVFILT_READ.
use super::*;
use std::{cell::RefCell, rc::Rc};

#[derive(Debug, Clone, Default)]
pub(super) struct Socket(Rc<RefCell<State>>);

#[derive(Debug)]
struct State {
    filter: [u8; 12],
    rcvbuf: u32,
}

impl Default for State {
    fn default() -> Self {
        Self {
            filter: [0; 12],
            rcvbuf: 32 * 1024,
        }
    }
}

impl DarwinProcess {
    pub(super) fn kernel_event_syscall(&mut self, num: u32, [fd, req, arg, value, len]: [u64; 5]) {
        if num == 97 {
            if (fd as u32, req as u32, arg as u32) != (32, 3, 1) {
                return self.set_bsd_err(ENOTSUP);
            }
            let fd = self.alloc_fd(FdEntry {
                kind: FdKind::KernelEvent(Socket::default()),
                flags: 2,
                cloexec: false,
            });
            return self.set_bsd_ok(fd as u64);
        }
        let Some(entry) = self.fds.get_mut(&(fd as i32)) else {
            return self.set_bsd_err(EBADF);
        };
        let FdKind::KernelEvent(socket) = &entry.kind else {
            return self.set_bsd_err(if num == 54 { ENOTTY } else { 38 });
        };
        let socket = socket.clone();
        let mut state = socket.0.borrow_mut();
        let success = match (num, req as u32) {
            (54, 0x800c6502) => self.vm.guest_read_bytes(arg, &mut state.filter), // SIOCSKEVFILT
            (54, 0x400c6503) => self.vm.guest_write_bytes(arg, &state.filter),    // SIOCGKEVFILT
            (54, 0x8004667e) => {
                // FIONBIO
                let Some(flag) = self.vm.read_u32(arg) else {
                    return self.set_bsd_err(EFAULT);
                };
                entry.flags = (entry.flags & !4) | if flag != 0 { 4 } else { 0 };
                true
            }
            (105, 0xffff) if arg == 0x1002 => {
                // SOL_SOCKET / SO_RCVBUF
                if len != 4 {
                    return self.set_bsd_err(EINVAL);
                }
                let Some(size) = self.vm.read_u32(value) else {
                    return self.set_bsd_err(EFAULT);
                };
                if size as i32 <= 0 {
                    return self.set_bsd_err(EINVAL);
                }
                state.rcvbuf = size;
                true
            }
            (118, 0xffff) if arg == 0x1002 => {
                let Some(size) = self.vm.read_u32(len) else {
                    return self.set_bsd_err(EFAULT);
                };
                if size < 4 {
                    return self.set_bsd_err(EINVAL);
                }
                self.vm.write_u32(value, state.rcvbuf) && self.vm.write_u32(len, 4)
            }
            _ => return self.set_bsd_err(if num == 54 { ENOTTY } else { ENOTSUP }),
        };
        if success {
            self.set_bsd_ok(0)
        } else {
            self.set_bsd_err(EFAULT)
        }
    }
}
