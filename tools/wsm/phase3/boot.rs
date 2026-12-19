// SPDX-License-Identifier: GPL-3.0-only
//! Capability handoff for a freshly created System Mode child.
use super::{Client, Task, staging};
use crate::ipc::Kernel;
use crate::private::Pipe;
use std::os::windows::io::RawHandle;
use std::sync::Arc;

#[unsafe(no_mangle)]
pub extern "C" fn phase3_boot_root() -> *mut Task {
    let Ok(vm) = staging() else {
        return std::ptr::null_mut();
    };
    let client = Client::local(Arc::new(Kernel::default()));
    Box::into_raw(Box::new(Task(client, vm)))
}

/// # Safety
/// Root is the exclusive task returned by phase3_boot_root. Two distinct,
/// valid pipe handles are consumed even on failure.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_boot_copy_send(
    root: &mut Task,
    name: u32,
    input: RawHandle,
    output: RawHandle,
) -> u32 {
    unsafe {
        phase3_boot_copy_send_v2(root, name, input, output, std::ptr::null_mut(), 0, std::ptr::null_mut())
    }
}

/// Return the child alias and optionally identify its WSM task for sender attribution.
///
/// # Safety
/// Same ownership requirements as phase3_boot_copy_send. Non-null output
/// pointers must be distinct and writable for one u32. Both are cleared
/// on failure. A nonzero second_name requires a second_alias output.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn phase3_boot_copy_send_v2(
    root: &mut Task,
    name: u32,
    input: RawHandle,
    output: RawHandle,
    child_task: *mut u32,
    second_name: u32,
    second_alias: *mut u32,
) -> u32 {
    if !child_task.is_null() {
        unsafe { child_task.write(0) };
    }
    let pipe = unsafe { Pipe::from_handles(input, output) };
    if !second_alias.is_null() {
        unsafe { second_alias.write(0) };
    } else if second_name != 0 {
        return 0;
    }
    let Some((kernel, parent)) = root.0.local_task() else {
        return 0;
    };
    let Ok((child, granted, extra)) = kernel.bootstrap_child(parent, name, second_name) else {
        return 0;
    };
    let Ok(task_id) = u32::try_from(child) else {
        kernel.detach(child);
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
    if !child_task.is_null() {
        unsafe { child_task.write(task_id) };
    }
    if !second_alias.is_null() {
        unsafe { second_alias.write(extra) };
    }
    granted
}

/// # Safety
/// Takes ownership of two distinct valid pipe handles, even on failure. The
/// supplied alias was granted to this pipe's task by phase3_boot_copy_send.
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

#[cfg(test)]
mod tests {
    use super::*;
    use crate::BUF;
    use std::os::windows::io::IntoRawHandle;
    use std::time::{Duration, Instant};

    #[test]
    fn boot_bootstrap_reports_child_task() {
        let mut root = unsafe { Box::from_raw(phase3_boot_root()) };
        let service = root.0.allocate(1).unwrap();
        let second = root.0.allocate(1).unwrap();
        assert_eq!(root.0.insert(service, service, 20), 0);
        for live in [false, true] {
            if live {
                assert_eq!(root.0.insert(second, second, 20), 0);
            }
            let baseline = root.0.stats().unwrap();
            let (parent_read, child_write) = std::io::pipe().unwrap();
            let (child_read, parent_write) = std::io::pipe().unwrap();
            let mut task = u32::MAX;
            let mut extra = u32::MAX;
            let alias = unsafe {
                phase3_boot_copy_send_v2(
                    &mut root,
                    service,
                    parent_read.into_raw_handle(),
                    parent_write.into_raw_handle(),
                    &mut task,
                    second,
                    &mut extra,
                )
            };
            if !live {
                assert_eq!((alias, task, extra), (0, 0, 0));
                assert_eq!(root.0.stats().unwrap(), baseline);
                continue;
            }
            assert_ne!(alias, 0);
            assert_ne!(extra, 0);
            assert_ne!(alias, extra);
            assert_ne!(task, 0);
            assert_ne!(task, root.0.pid());
            let child = unsafe {
                phase3_boot_attach(child_read.into_raw_handle(), child_write.into_raw_handle(), alias)
            };
            assert!(!child.is_null());
            let mut child = unsafe { Box::from_raw(child) };
            assert_eq!(task, child.0.pid());
            assert_eq!(child.0.port_type(alias), Ok(1 << 16));
            assert_eq!(child.0.port_type(extra), Ok(1 << 16));
            for (destination, receive) in [(alias, service), (extra, second)] {
                for (i, word) in [19, 24, destination, 0, 0, 0x4455].into_iter().enumerate() {
                    assert!(child.1.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()));
                }
                assert_eq!(child.0.mach_msg(&mut child.1, BUF, 24, 0, 0, 0, 0x11, 0), 0);
                assert_eq!(root.0.mach_msg(&mut root.1, 0, 0, BUF, 64, receive, 0x102, 0), 0);
                assert_eq!(root.0.last_sender(), task);
            }
        }
    }

    #[test]
    fn boot_bootstrap_copies_only_a_live_send_right() {
        let root = unsafe { Box::from_raw(phase3_boot_root()) };
        let mut root = root;
        let baseline = root.0.stats().unwrap();
        let dummy = root.0.allocate(1).unwrap();
        let service = root.0.allocate(1).unwrap();
        let (parent_read, child_write) = std::io::pipe().unwrap();
        let (child_read, parent_write) = std::io::pipe().unwrap();
        assert_eq!(
            unsafe {
                phase3_boot_copy_send(
                    &mut root,
                    service,
                    parent_read.into_raw_handle(),
                    parent_write.into_raw_handle(),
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
            phase3_boot_copy_send(
                &mut root,
                service,
                parent_read.into_raw_handle(),
                parent_write.into_raw_handle(),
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
        let once = root.1.read_u32(BUF + 8).unwrap();
        for (i, word) in [18, 24, once, 0, 0, 0x6677].into_iter().enumerate() {
            assert!(root.1.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()));
        }
        assert_eq!(root.0.mach_msg(&mut root.1, BUF, 24, 0, 0, 0, 0x11, 0), 0);
        assert_ne!(root.0.mach_msg(&mut root.1, BUF, 24, 0, 0, 0, 0x11, 0), 0);
        assert_eq!(child.0.mach_msg(&mut child.1, 0, 0, BUF, 64, reply, 0x102, 0), 0);
        assert_eq!(child.1.read_u32(BUF + 20), Some(0x6677));
        drop(child);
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
}
