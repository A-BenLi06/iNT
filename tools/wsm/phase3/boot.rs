// SPDX-License-Identifier: GPL-3.0-only
//! Capability handoff for a freshly created System Mode child.
use super::{Client, Task, staging};
use crate::ipc::{BootAudit, Kernel};
use crate::private::Pipe;
use std::os::windows::io::RawHandle;
use std::sync::Arc;

#[unsafe(no_mangle)]
pub extern "C" fn phase3_boot_root_v2(pid: u32, uid: u32, gid: u32) -> *mut Task {
    let Ok(vm) = staging() else {
        return std::ptr::null_mut();
    };
    let kernel = Arc::new(Kernel::default());
    let client = Client::local(kernel.clone());
    if kernel.bind_boot_audit(client.pid().into(), BootAudit { pid, uid, gid }).is_err() {
        return std::ptr::null_mut();
    }
    Box::into_raw(Box::new(Task(client, vm)))
}

/// # Safety
/// Root is the exclusive task returned by phase3_boot_root_v2. Two distinct,
/// valid pipe handles are consumed even on failure.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_boot_copy_send_v2(
    root: &mut Task,
    name: u32,
    input: RawHandle,
    output: RawHandle,
    pid: u32,
    uid: u32,
    gid: u32,
) -> u32 {
    let pipe = unsafe { Pipe::from_handles(input, output) };
    let Some((kernel, parent)) = root.0.local_task() else {
        return 0;
    };
    let Ok((child, granted)) = kernel.bootstrap_child(parent, name, BootAudit { pid, uid, gid }) else {
        return 0;
    };
    let server = kernel.clone();
    if std::thread::Builder::new()
        .spawn(move || pipe.serve_task(&server, child))
        .is_err()
    {
        kernel.detach(child);
        return 0;
    }
    granted
}

/// # Safety
/// Takes ownership of two distinct valid pipe handles, even on failure. The
/// supplied alias was granted to this pipe's task by phase3_boot_copy_send_v2.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_boot_attach(
    input: RawHandle,
    output: RawHandle,
    name: u32,
) -> *mut Task {
    let pipe = unsafe { Pipe::from_handles(input, output) };
    let (Some(mut client), Ok(vm)) = (Client::private(pipe), staging()) else {
        return std::ptr::null_mut();
    };
    if client.port_type(name) != Ok(1 << 16) {
        return std::ptr::null_mut();
    }
    Box::into_raw(Box::new(Task(client, vm)))
}

/// # Safety
/// Audit points to three writable words in the host, never in guest memory.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_boot_received_audit(task: &Task, audit: *mut [u32; 3]) {
    let BootAudit { pid, uid, gid } = task.0.last_boot_audit().unwrap_or_default();
    unsafe { audit.write([pid, uid, gid]) };
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::BUF;
    use std::os::windows::io::IntoRawHandle;
    use std::time::{Duration, Instant};

    #[test]
    fn boot_bootstrap_copies_only_a_live_send_right() {
        let root = unsafe { Box::from_raw(phase3_boot_root_v2(1, 0, 0)) };
        let mut root = root;
        let baseline = root.0.stats().unwrap();
        let dummy = root.0.allocate(1).unwrap();
        let service = root.0.allocate(1).unwrap();
        let (parent_read, child_write) = std::io::pipe().unwrap();
        let (child_read, parent_write) = std::io::pipe().unwrap();
        assert_eq!(
            unsafe {
                phase3_boot_copy_send_v2(
                    &mut root,
                    service,
                    parent_read.into_raw_handle(),
                    parent_write.into_raw_handle(),
                    2,
                    501,
                    501,
                )
            },
            0,
            "a bare receive right is not an inheritable send right",
        );
        drop((child_read, child_write));
        assert_eq!(root.0.insert(service, service, 20), 0); // MAKE_SEND
        let (parent_read, child_write) = std::io::pipe().unwrap();
        let (child_read, parent_write) = std::io::pipe().unwrap();
        let alias = unsafe {
            phase3_boot_copy_send_v2(
                &mut root,
                service,
                parent_read.into_raw_handle(),
                parent_write.into_raw_handle(),
                2,
                501,
                501,
            )
        };
        assert_ne!(alias, 0);
        assert_ne!(alias, service);
        let child = unsafe {
            phase3_boot_attach(child_read.into_raw_handle(), child_write.into_raw_handle(), alias)
        };
        assert!(!child.is_null());
        let mut child = unsafe { Box::from_raw(child) };
        assert_ne!(child.0.pid(), root.0.pid());
        assert_eq!(root.0.port_type(service), Ok((1 << 16) | (1 << 17)));
        assert_eq!(child.0.port_type(alias), Ok(1 << 16));
        assert_eq!(child.0.destroy(service), 15, "parent names are private to the parent task");
        let reply = child.0.allocate(1).unwrap();
        for (i, word) in [0x1513, 24, alias, reply, 0, 0x4455].into_iter().enumerate() {
            assert!(child.1.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()));
        }
        assert_eq!(child.0.mach_msg(&mut child.1, BUF, 24, 0, 0, 0, 0x11, 0), 0);
        assert_eq!(root.0.mach_msg(&mut root.1, 0, 0, BUF, 64, service, 0x102, 0), 0);
        assert_eq!(root.1.read_u32(BUF + 20), Some(0x4455));
        assert_eq!(root.0.last_sender(), child.0.pid());
        assert_eq!(root.0.last_boot_audit(), Some(BootAudit { pid: 2, uid: 501, gid: 501 }));
        let once = root.1.read_u32(BUF + 8).unwrap();
        for (i, word) in [18, 24, once, 0, 0, 0x6677].into_iter().enumerate() {
            assert!(root.1.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()));
        }
        assert_eq!(root.0.mach_msg(&mut root.1, BUF, 24, 0, 0, 0, 0x11, 0), 0);
        assert_ne!(root.0.mach_msg(&mut root.1, BUF, 24, 0, 0, 0, 0x11, 0), 0);
        assert_eq!(child.0.mach_msg(&mut child.1, 0, 0, BUF, 64, reply, 0x102, 0), 0);
        assert_eq!(child.1.read_u32(BUF + 20), Some(0x6677));
        assert_eq!(child.0.last_sender(), root.0.pid());
        assert_eq!(child.0.last_boot_audit(), Some(BootAudit { pid: 1, uid: 0, gid: 0 }));

        // A queued datagram keeps its identity after the sending pipe closes.
        for (i, word) in [19, 24, alias, 0, 0, 0x7788].into_iter().enumerate() {
            assert!(child.1.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()));
        }
        let transport_id = child.0.pid();
        assert_eq!(child.0.mach_msg(&mut child.1, BUF, 24, 0, 0, 0, 0x11, 0), 0);
        drop(child);
        let deadline = Instant::now() + Duration::from_secs(2);
        while root.0.stats().unwrap().tasks != baseline.tasks {
            assert!(Instant::now() < deadline, "private pipe did not detach");
            std::thread::yield_now();
        }
        assert_eq!(root.0.mach_msg(&mut root.1, 0, 0, BUF, 64, service, 0x102, 0), 0);
        assert_eq!(root.1.read_u32(BUF + 20), Some(0x7788));
        assert_eq!(root.0.last_sender(), transport_id);
        assert_eq!(root.0.last_boot_audit(), Some(BootAudit { pid: 2, uid: 501, gid: 501 }));
        assert_ne!(root.0.mach_msg(&mut root.1, 0, 0, BUF, 64, service, 0x102, 0), 0);
        assert_eq!(root.0.last_boot_audit(), None);
        assert_eq!(root.0.destroy(dummy), 0);
        assert_eq!(root.0.destroy(service), 0);
        let deadline = Instant::now() + Duration::from_secs(2);
        loop {
            if root.0.stats().unwrap() == baseline {
                break;
            }
            assert!(Instant::now() < deadline, "dropped child task must release its rights and ports");
            std::thread::yield_now();
        }
    }

    #[test]
    fn boot_bootstrap_default_task_has_no_audit_identity() {
        let mut client = Client::default();
        let mut vm = staging().unwrap();
        let receive = client.allocate(1).unwrap();
        assert_eq!(client.insert(receive, receive, 20), 0);
        for (i, word) in [19, 24, receive, 0, 0, 0x7711].into_iter().enumerate() {
            assert!(vm.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()));
        }
        assert_eq!(client.mach_msg(&mut vm, BUF, 24, 0, 0, 0, 0x11, 0), 0);
        assert_eq!(client.mach_msg(&mut vm, 0, 0, BUF, 64, receive, 0x102, 0), 0);
        assert_eq!(client.last_sender(), client.pid());
        assert_eq!(client.last_boot_audit(), None);
    }
}
