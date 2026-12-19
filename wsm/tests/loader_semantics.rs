//! Mach-O and dyld cache regressions that do not require an installed Apple runtime.
#![cfg(all(windows, target_arch = "x86_64"))]

use std::{fs, path::PathBuf};
use wsm::loader::{
    CPU_TYPE_ARM64, DEFAULT_EXE_BASE, LC_SEGMENT_64, LC_UNIXTHREAD, MH_MAGIC_64, map_shared_cache,
    parse_macho64,
};
use wsm::runtime::DarwinProcess;
use wsm::vfs::GuestVfs;
use wsm::vm::{GUEST_PAGE_SIZE, PROT_EXEC, PROT_READ, SHARED_REGION_BASE_ARM64, VmSpace};

struct Fixture(PathBuf);

impl Fixture {
    fn new(name: &str) -> Self {
        let path = std::env::temp_dir().join(format!("wsm-loader-{}-{name}", std::process::id()));
        fs::create_dir(&path).unwrap();
        fs::create_dir_all(path.join("rootfs/bin")).unwrap();
        fs::create_dir(path.join("cache")).unwrap();
        Self(path)
    }

    fn cache_path(&self, suffix: &str) -> PathBuf {
        self.0
            .join(format!("cache/dyld_shared_cache_arm64e{suffix}"))
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0);
    }
}

fn put32(buf: &mut [u8], offset: usize, value: u32) {
    buf[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}

fn put64(buf: &mut [u8], offset: usize, value: u64) {
    buf[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
}

fn static_image() -> Vec<u8> {
    let mut image = vec![0u8; 0x1010];
    put32(&mut image, 0, MH_MAGIC_64);
    put32(&mut image, 4, CPU_TYPE_ARM64);
    put32(&mut image, 12, 2); // MH_EXECUTE
    put32(&mut image, 16, 2);
    put32(&mut image, 20, 72 + 288);
    let seg = &mut image[32..104];
    put32(seg, 0, LC_SEGMENT_64);
    put32(seg, 4, 72);
    seg[8..14].copy_from_slice(b"__TEXT");
    put64(seg, 24, DEFAULT_EXE_BASE);
    put64(seg, 32, GUEST_PAGE_SIZE);
    put64(seg, 48, 0x1010);
    put32(seg, 56, PROT_READ | PROT_EXEC);
    put32(seg, 60, PROT_READ | PROT_EXEC);
    let thread = &mut image[104..392];
    put32(thread, 0, LC_UNIXTHREAD);
    put32(thread, 4, 288);
    put32(thread, 8, 6);
    put32(thread, 12, 68);
    put64(thread, 16 + 256, DEFAULT_EXE_BASE + 0x1000);
    put32(&mut image, 0x1000, 0xf940_03e0); // ldr x0, [sp]
    put32(&mut image, 0x1004, 0xd100_0800); // sub x0, x0, #2
    put32(&mut image, 0x1008, 0xd280_0030); // mov x16, #1
    put32(&mut image, 0x100c, 0xd400_1001); // BSD exit(argc - 2)
    image
}

fn cache_image(main: bool, uuid: u8) -> Vec<u8> {
    let mut image = vec![0u8; GUEST_PAGE_SIZE as usize];
    image[..8].copy_from_slice(b"dyld_v1 ");
    image[0x58..0x68].fill(uuid);
    put32(&mut image, 0x10, 0x200); // mappingOffset
    put32(&mut image, 0x14, 1);
    let base = SHARED_REGION_BASE_ARM64 + if main { 0 } else { GUEST_PAGE_SIZE };
    put64(&mut image, 0x200, base);
    put64(&mut image, 0x208, GUEST_PAGE_SIZE);
    put32(&mut image, 0x218, PROT_READ);
    put32(&mut image, 0x21c, PROT_READ);
    if main {
        put32(&mut image, 0x188, 0x220);
        put32(&mut image, 0x18c, 1);
        image[0x220..0x230].fill(0xbb);
        put64(&mut image, 0x230, GUEST_PAGE_SIZE);
        image[0x238..0x23b].copy_from_slice(b".01");
    }
    image
}

#[test]
fn static_unixthread_starts_at_argc_and_preserves_rx_maxprot() {
    let fixture = Fixture::new("static");
    fs::write(fixture.0.join("rootfs/bin/test"), static_image()).unwrap();
    fs::write(fixture.cache_path(""), cache_image(true, 0xaa)).unwrap();
    fs::write(fixture.cache_path(".01"), cache_image(false, 0xbb)).unwrap();
    let mut proc = DarwinProcess::spawn(
        &fixture.0,
        "/",
        "/bin/test",
        &["arg".into()],
        &["K=V".into()],
        true,
        false,
    )
    .unwrap();
    let sp = proc.loaded.initial_sp;
    assert_eq!(sp % 16, 0);
    assert_eq!(proc.loaded.dyld_mh_addr, None);
    assert_eq!(proc.vm.read_u64(sp), Some(2));
    let string_at = |slot| {
        proc.vm
            .read_cstring(proc.vm.read_u64(sp + slot).unwrap(), 256)
            .unwrap()
    };
    assert_eq!(string_at(8), "/bin/test");
    assert_eq!(string_at(16), "arg");
    assert_eq!(proc.vm.read_u64(sp + 24), Some(0));
    assert_eq!(string_at(32), "K=V");
    assert_eq!(proc.vm.read_u64(sp + 40), Some(0));
    let apple = (48..512)
        .step_by(8)
        .take_while(|&slot| proc.vm.read_u64(sp + slot) != Some(0))
        .map(string_at)
        .collect::<Vec<_>>();
    assert!(
        apple
            .iter()
            .any(|s| s == "dyld_shared_cache_uuid=AAAAAAAA-AAAA-AAAA-AAAA-AAAAAAAAAAAA")
    );
    let (_, _, prot, max_prot) = proc.vm.query_region(DEFAULT_EXE_BASE).unwrap();
    assert_eq!(
        (prot, max_prot),
        (PROT_READ | PROT_EXEC, PROT_READ | PROT_EXEC)
    );
    assert_eq!(proc.run().unwrap(), 0);
}

#[test]
fn truncated_commands_and_segments_are_rejected() {
    let mut image = static_image();
    assert!(parse_macho64(&image[..image.len() - 1]).is_err());
    put32(&mut image, 20, 72 + 287);
    assert!(parse_macho64(&image).is_err());
}

#[test]
fn missing_or_mismatched_subcache_is_rejected_before_mapping() {
    let fixture = Fixture::new("subcache");
    fs::write(fixture.cache_path(""), cache_image(true, 0xaa)).unwrap();
    let mut vm = VmSpace::new();
    let mut vfs = GuestVfs::open(&fixture.0).unwrap();
    let err = map_shared_cache(&mut vm, &mut vfs).unwrap_err();
    assert!(err.contains(".01"), "{err}");
    assert!(vm.read_u64(SHARED_REGION_BASE_ARM64).is_none());
    fs::write(fixture.cache_path(".01"), cache_image(false, 0xcc)).unwrap();
    let err = map_shared_cache(&mut vm, &mut vfs).unwrap_err();
    assert!(
        err.contains(".01") && err.contains("UUID mismatch"),
        "{err}"
    );
    assert!(vm.read_u64(SHARED_REGION_BASE_ARM64).is_none());
}
