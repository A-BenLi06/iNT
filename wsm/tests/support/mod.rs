use std::fs;
use wsm::loader::{
    CPU_SUBTYPE_ARM64E, CPU_TYPE_ARM64, FAT_MAGIC, LC_LOAD_DYLINKER, LC_SEGMENT_64, LC_UNIXTHREAD,
    MH_MAGIC_64,
};
use wsm::runtime::DarwinProcess;
use wsm::vm::{PROT_EXEC, PROT_READ};

pub fn build_synthetic_macho64(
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

pub struct Fixture(pub std::path::PathBuf);

impl Drop for Fixture {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

impl Fixture {
    pub fn new() -> Self {
        use std::sync::atomic::{AtomicUsize, Ordering};
        static NEXT_ID: AtomicUsize = AtomicUsize::new(0);
        let tmp = std::env::temp_dir().join(format!(
            "wsm_test_loader_mig_{}_{}",
            std::process::id(),
            NEXT_ID.fetch_add(1, Ordering::Relaxed),
        ));
        fs::create_dir(&tmp).unwrap();
        fs::create_dir_all(tmp.join("rootfs/bin")).unwrap();
        fs::create_dir_all(tmp.join("rootfs/usr/lib")).unwrap();
        fs::create_dir_all(tmp.join("Data/private/tmp")).unwrap();

        // Enter the trap supplied in x16, then pass its return value to BSD exit.
        let dyld_code = [
            0xD400_1001, // svc #0x80
            0xD280_0030, // movz x16, #1
            0xD400_1001, // svc #0x80
        ];
        let dyld = build_synthetic_macho64(0, &dyld_code, None, Some(0x1000));
        let exe =
            build_synthetic_macho64(0x1_0000_0000, &[0xD503_201F], Some("/usr/lib/dyld"), None);
        fs::write(tmp.join("rootfs/usr/lib/dyld"), dyld).unwrap();
        fs::write(tmp.join("rootfs/bin/testprog"), wrap_in_fat(&exe)).unwrap();
        Self(tmp)
    }

    pub fn spawn(&self, cwd: &str) -> Result<DarwinProcess, String> {
        DarwinProcess::spawn(
            &self.0,
            cwd,
            "/bin/testprog",
            &["arg1".into()],
            &["PATH=/bin".into()],
            true,
            false,
        )
    }
}

pub fn trap(proc: &mut DarwinProcess, number: i32, args: &[u64]) -> i32 {
    proc.ctx.pc = proc.loaded.entry_pc;
    proc.ctx.x[..args.len()].copy_from_slice(args);
    proc.ctx.x[16] = number as u64;
    proc.run().unwrap()
}
