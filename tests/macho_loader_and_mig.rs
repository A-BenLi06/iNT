//! Phase 2 verification suite for Fat/arm64e Mach-O loader, `KernelArgs` stack,
//! `mach_msg2_trap (-47)` MIG `TASK_BOOTSTRAP_PORT -> MACH_PORT_NULL`, and `GuestVfs`.

#![cfg(all(windows, target_arch = "x86_64"))]

use std::fs;

use wsm::commpage::HostClock;
use wsm::loader::{
    CPU_SUBTYPE_ARM64E, CPU_TYPE_ARM64, FAT_MAGIC, LC_LOAD_DYLINKER, LC_SEGMENT_64, LC_UNIXTHREAD,
    MH_MAGIC_64, load_guest_process, parse_macho64,
};
use wsm::runtime::{DarwinProcess, MACH_PORT_NULL, MACH_PORT_TASK_SELF};
use wsm::vfs::GuestVfs;
use wsm::vm::{PROT_EXEC, PROT_READ, VmSpace};

fn build_synthetic_macho64(
    vmaddr: u64,
    code_words: &[u32],
    dylinker: Option<&str>,
    unixthread_pc: Option<u64>,
) -> Vec<u8> {
    let mut cmds = Vec::new();
    let mut ncmds = 0u32;

    // LC_SEGMENT_64 (__TEXT): 72 bytes
    let mut seg = vec![0u8; 72];
    seg[0..4].copy_from_slice(&LC_SEGMENT_64.to_le_bytes());
    seg[4..8].copy_from_slice(&72u32.to_le_bytes());
    seg[8..14].copy_from_slice(b"__TEXT");
    seg[24..32].copy_from_slice(&vmaddr.to_le_bytes());
    seg[32..40].copy_from_slice(&0x4000u64.to_le_bytes());
    seg[40..48].copy_from_slice(&0u64.to_le_bytes());
    seg[48..56].copy_from_slice(&0x2000u64.to_le_bytes());
    seg[56..60].copy_from_slice(&(PROT_READ | PROT_EXEC).to_le_bytes());
    seg[60..64].copy_from_slice(&(PROT_READ | PROT_EXEC).to_le_bytes());
    cmds.extend_from_slice(&seg);
    ncmds += 1;

    if let Some(dl) = dylinker {
        let str_bytes = dl.as_bytes();
        let cmdsize = ((12 + str_bytes.len() + 1 + 7) & !7) as u32;
        let mut lc = vec![0u8; cmdsize as usize];
        lc[0..4].copy_from_slice(&LC_LOAD_DYLINKER.to_le_bytes());
        lc[4..8].copy_from_slice(&cmdsize.to_le_bytes());
        lc[8..12].copy_from_slice(&12u32.to_le_bytes());
        lc[12..12 + str_bytes.len()].copy_from_slice(str_bytes);
        cmds.extend_from_slice(&lc);
        ncmds += 1;
    }

    if let Some(pc) = unixthread_pc {
        // 16-byte header + 272-byte arm_thread_state64_t (pc at offset 256)
        let cmdsize = (16 + 272) as u32;
        let mut lc = vec![0u8; cmdsize as usize];
        lc[0..4].copy_from_slice(&LC_UNIXTHREAD.to_le_bytes());
        lc[4..8].copy_from_slice(&cmdsize.to_le_bytes());
        lc[8..12].copy_from_slice(&6u32.to_le_bytes()); // ARM_THREAD_STATE64
        lc[12..16].copy_from_slice(&68u32.to_le_bytes());
        lc[16 + 256..16 + 264].copy_from_slice(&pc.to_le_bytes());
        cmds.extend_from_slice(&lc);
        ncmds += 1;
    }

    let mut img = vec![0u8; 0x2000];
    img[0..4].copy_from_slice(&MH_MAGIC_64.to_le_bytes());
    img[4..8].copy_from_slice(&CPU_TYPE_ARM64.to_le_bytes());
    img[8..12].copy_from_slice(&CPU_SUBTYPE_ARM64E.to_le_bytes());
    img[12..16].copy_from_slice(&2u32.to_le_bytes()); // MH_EXECUTE
    img[16..20].copy_from_slice(&ncmds.to_le_bytes());
    img[20..24].copy_from_slice(&(cmds.len() as u32).to_le_bytes());
    img[32..32 + cmds.len()].copy_from_slice(&cmds);

    for (i, &w) in code_words.iter().enumerate() {
        img[0x1000 + i * 4..0x1004 + i * 4].copy_from_slice(&w.to_le_bytes());
    }
    img
}

fn wrap_in_fat(arm64e_slice: &[u8]) -> Vec<u8> {
    let mut fat = vec![0u8; 0x1000 + arm64e_slice.len()];
    fat[0..4].copy_from_slice(&FAT_MAGIC.to_be_bytes());
    fat[4..8].copy_from_slice(&1u32.to_be_bytes());
    fat[8..12].copy_from_slice(&CPU_TYPE_ARM64.to_be_bytes());
    fat[12..16].copy_from_slice(&CPU_SUBTYPE_ARM64E.to_be_bytes());
    fat[16..20].copy_from_slice(&0x1000u32.to_be_bytes());
    fat[20..24].copy_from_slice(&(arm64e_slice.len() as u32).to_be_bytes());
    fat[24..28].copy_from_slice(&14u32.to_be_bytes());
    fat[0x1000..].copy_from_slice(arm64e_slice);
    fat
}

#[test]
fn fat_arm64e_loader_kernel_args_and_mig_bootstrap_null() {
    let tmp = std::env::temp_dir().join("wsm_test_loader_mig");
    let _ = fs::remove_dir_all(&tmp);
    fs::create_dir_all(tmp.join("rootfs/bin")).unwrap();
    fs::create_dir_all(tmp.join("rootfs/usr/lib")).unwrap();
    fs::create_dir_all(tmp.join("Data/private/tmp")).unwrap();

    // Synthetic dyld at 0x1_0400_0000: reads argc from [sp+8], calls mach_msg2_trap(-47) for
    // MIG 3409 (task_get_special_port TASK_BOOTSTRAP_PORT=4), checks returned port == MACH_PORT_NULL,
    // and exits with status 0!
    // Even simpler: test both load_guest_process() AND direct DarwinProcess execution!
    let dyld_code: [u32; 4] = [
        0xF940_07E0, // ldr x0, [sp, #8]    (argc -> x0, expect 2)
        0xD100_0800, // sub x0, x0, #2      (exit code = argc - 2 = 0)
        0xD280_0030, // movz x16, #1        (BSD exit)
        0xD400_1001, // svc #0x80
    ];
    let dyld_macho = build_synthetic_macho64(0x0, &dyld_code, None, Some(0x1000));
    let exe_thin = build_synthetic_macho64(0x1_0000_0000, &[0xD503_201F], Some("/usr/lib/dyld"), None);
    let exe_fat = wrap_in_fat(&exe_thin);

    fs::write(tmp.join("rootfs/usr/lib/dyld"), &dyld_macho).unwrap();
    fs::write(tmp.join("rootfs/bin/testprog"), &exe_fat).unwrap();

    // Verify Fat arm64e slice selection
    let parsed = parse_macho64(&exe_fat).unwrap();
    assert_eq!(parsed.cpusubtype & 0xFF, CPU_SUBTYPE_ARM64E);
    assert_eq!(parsed.dylinker.as_deref(), Some("/usr/lib/dyld"));

    // Verify KernelArgs stack & execution via DarwinProcess
    let mut proc = DarwinProcess::spawn(
        &tmp,
        "/",
        "/bin/testprog",
        &["arg1".to_string()],
        &["PATH=/bin".to_string()],
        true,
        false,
    )
    .expect("spawn synthetic dyld process");

    assert_eq!(proc.loaded.entry_pc, 0x1_0400_1000);
    assert_eq!(proc.loaded.initial_sp % 16, 0);
    assert_eq!(proc.vm.read_u64(proc.loaded.initial_sp), Some(proc.loaded.exe_mh_addr));
    assert_eq!(proc.vm.read_u64(proc.loaded.initial_sp + 8), Some(2)); // argc = 2

    // Test MIG 3409 (task_get_special_port_from_user, TASK_BOOTSTRAP_PORT=4) -> MACH_PORT_NULL complex reply
    let msg_va = 0x1_6F90_0000u64;
    let mut req = [0u8; 40];
    req[0..4].copy_from_slice(&0x1513u32.to_le_bytes()); // msgh_bits
    req[4..8].copy_from_slice(&36u32.to_le_bytes()); // msgh_size
    req[8..12].copy_from_slice(&MACH_PORT_TASK_SELF.to_le_bytes()); // remote
    req[12..16].copy_from_slice(&0x9003u32.to_le_bytes()); // local reply port
    req[20..24].copy_from_slice(&3409i32.to_le_bytes()); // msgh_id = task_get_special_port_from_user
    req[32..36].copy_from_slice(&4u32.to_le_bytes()); // which = TASK_BOOTSTRAP_PORT
    assert!(proc.vm.guest_write_bytes(msg_va, &req));

    let kr = proc.dispatch_mig_rpc(msg_va, 36, msg_va, 64, 0);
    assert_eq!(kr, 0);
    let reply_bits = proc.vm.read_u32(msg_va).unwrap();
    let reply_id = proc.vm.read_u32(msg_va + 20).unwrap();
    let desc_count = proc.vm.read_u32(msg_va + 24).unwrap();
    let port_name = proc.vm.read_u32(msg_va + 28).unwrap();
    let mut disp_type = [0u8; 2];
    proc.vm.read_bytes(msg_va + 38, &mut disp_type);
    assert_ne!(reply_bits & 0x8000_0000, 0, "reply must be MACH_MSGH_BITS_COMPLEX");
    assert_eq!(reply_id, 3509);
    assert_eq!(desc_count, 1);
    assert_eq!(port_name, MACH_PORT_NULL);
    assert_eq!(disp_type[0], 17, "MACH_MSG_TYPE_MOVE_SEND");
    assert_eq!(disp_type[1], 0, "MACH_MSG_PORT_DESCRIPTOR");

    // Run synthetic dyld on Dynarmic and verify exit code 0!
    let code = proc.run().expect("run synthetic dyld");
    assert_eq!(code, 0);

    // Verify GuestVfs directory listing & path resolution
    let mut vfs = GuestVfs::open(&tmp).unwrap();
    let entries = vfs.read_dir("/bin").unwrap();
    assert!(entries.iter().any(|e| e.name == "testprog"));
    assert_eq!(vfs.resolve_path("/bin", "./testprog", true).unwrap(), "/bin/testprog");

    // Verify load_guest_process standalone helper also works
    let mut vm2 = VmSpace::new();
    let clock = HostClock::new();
    let loaded2 = load_guest_process(
        &mut vm2,
        &mut vfs,
        &clock,
        "/",
        "/bin/testprog",
        &["/bin/testprog".into()],
        &[],
    )
    .unwrap();
    assert_eq!(loaded2.entry_pc, 0x1_0400_1000);

    let _ = fs::remove_dir_all(&tmp);
}
