//! Build and dispatch guest Mach memory-entry requests through mach_msg.
use super::support::trap;
use wsm::runtime::{DarwinProcess, MACH_PORT_TASK_SELF};

pub(super) fn request(p: &mut DarwinProcess, msg: u64, id: u32, len: u32, name: u32) {
    let head = [
        0x8000_1513,
        len,
        MACH_PORT_TASK_SELF,
        0x9003,
        0,
        id,
        1,
        name,
        0,
        19 << 16,
        0,
        1,
    ];
    let mut bytes: Vec<_> = head.into_iter().flat_map(u32::to_le_bytes).collect();
    bytes.resize(len as usize, 0);
    assert!(p.vm.guest_write_bytes(msg, &bytes));
}

pub(super) fn make_entry(
    p: &mut DarwinProcess,
    addr: u64,
    size: u64,
    flags: u32,
) -> Result<(u32, u64), u32> {
    let msg = p.loaded.initial_sp - 512;
    request(p, msg, 4817, 68, 0);
    assert!(p.vm.write_u64(msg + 48, size));
    assert!(p.vm.write_u64(msg + 56, addr));
    assert!(p.vm.write_u32(msg + 64, flags));
    assert_eq!(trap(p, -31, &[msg, 3, 68, 64, 0x9003, 0, 0]), 0);
    assert_eq!(p.vm.read_u32(msg + 20), Some(4917));
    if p.vm.read_u32(msg + 4) == Some(36) {
        return Err(p.vm.read_u32(msg + 32).unwrap());
    }
    assert_eq!(p.vm.read_u32(msg + 4), Some(56));
    assert_eq!(p.vm.read_u32(msg + 24), Some(1));
    Ok((
        p.vm.read_u32(msg + 28).unwrap(),
        p.vm.read_u64(msg + 48).unwrap(),
    ))
}

pub(super) fn map_entry(
    p: &mut DarwinProcess,
    name: u32,
    size: u64,
    offset: u64,
    prot: u32,
) -> Result<u64, u32> {
    map_into(p, MACH_PORT_TASK_SELF, name, size, offset, prot)
}

pub(super) fn map_into(
    p: &mut DarwinProcess,
    task: u32,
    name: u32,
    size: u64,
    offset: u64,
    prot: u32,
) -> Result<u64, u32> {
    map_with_copy(p, task, name, size, offset, prot, false)
}

pub(super) fn map_with_copy(
    p: &mut DarwinProcess,
    task: u32,
    name: u32,
    size: u64,
    offset: u64,
    prot: u32,
    copy: bool,
) -> Result<u64, u32> {
    map_with_flags(p, task, name, size, offset, prot, copy, 1)
}

#[allow(clippy::too_many_arguments)]
pub(super) fn map_with_flags(
    p: &mut DarwinProcess,
    task: u32,
    name: u32,
    size: u64,
    offset: u64,
    prot: u32,
    copy: bool,
    flags: u32,
) -> Result<u64, u32> {
    let msg = p.loaded.initial_sp - 512;
    request(p, msg, 4811, 100, name);
    assert!(p.vm.write_u32(msg + 8, task));
    assert!(p.vm.write_u64(msg + 56, size));
    assert!(p.vm.write_u32(msg + 72, flags));
    assert!(p.vm.write_u64(msg + 76, offset));
    assert!(p.vm.write_u32(msg + 84, u32::from(copy)));
    assert!(p.vm.write_u32(msg + 88, prot));
    assert!(p.vm.write_u32(msg + 92, prot));
    assert!(p.vm.write_u32(msg + 96, 2)); // VM_INHERIT_NONE
    assert_eq!(trap(p, -31, &[msg, 0x113, 100, 64, 0x9003, 1000, 0]), 0);
    assert_eq!(p.vm.read_u32(msg + 20), Some(4911));
    match p.vm.read_u32(msg + 32).unwrap() {
        0 => Ok(p.vm.read_u64(msg + 36).unwrap()),
        code => Err(code),
    }
}
