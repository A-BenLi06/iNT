use std::fs;

use wsm_fwprep::cache::arm64e_rewrite::{
    A64_NOP, A64_RET_X30, SVC_IMM_LDRAA_FALLBACK, SVC_IMM_MRS_TPIDR_BASE, SVC_IMM_MRS_TPIDRRO_BASE,
    SVC_IMM_MSR_TPIDR_BASE, encode_and_strip_top16, encode_svc, read_cache_patches,
};
use wsm_fwprep::cache::dsc::prepare_shared_cache;

const PAGE: usize = 0x4000; // 16 KiB Apple Silicon page

fn build_mini_macho(vm_base: u64, code_words: &[u32], data_words: &[u32]) -> Vec<u8> {
    // Mach-O 64 header (32) + 1 LC_SEGMENT_64 (72 + 2*80 = 232) = 264 bytes -> pad to 0x200
    // Code section at file_off 0x200 (vm_base + 0x200)
    // Data section at file_off 0x400 (vm_base + 0x400)
    let mut buf = vec![0u8; 0x600];
    // mach_header_64
    buf[0..4].copy_from_slice(&0xFEED_FACFu32.to_le_bytes());
    buf[4..8].copy_from_slice(&0x0100_000Cu32.to_le_bytes()); // CPU_TYPE_ARM64
    buf[16..20].copy_from_slice(&1u32.to_le_bytes()); // ncmds = 1
    buf[20..24].copy_from_slice(&232u32.to_le_bytes()); // sizeofcmds

    // LC_SEGMENT_64 at offset 32
    let lc = 32;
    buf[lc..lc + 4].copy_from_slice(&0x19u32.to_le_bytes()); // LC_SEGMENT_64
    buf[lc + 4..lc + 8].copy_from_slice(&232u32.to_le_bytes());
    buf[lc + 8..lc + 14].copy_from_slice(b"__TEXT");
    buf[lc + 24..lc + 32].copy_from_slice(&vm_base.to_le_bytes());
    buf[lc + 32..lc + 40].copy_from_slice(&0x600u64.to_le_bytes());
    buf[lc + 64..lc + 68].copy_from_slice(&2u32.to_le_bytes()); // nsects = 2

    // Section 0: __text (S_ATTR_PURE_INSTRUCTIONS = 0x80000000)
    let s0 = lc + 72;
    buf[s0..s0 + 6].copy_from_slice(b"__text");
    buf[s0 + 16..s0 + 22].copy_from_slice(b"__TEXT");
    buf[s0 + 32..s0 + 40].copy_from_slice(&(vm_base + 0x200).to_le_bytes());
    buf[s0 + 40..s0 + 48].copy_from_slice(&((code_words.len() * 4) as u64).to_le_bytes());
    buf[s0 + 48..s0 + 52].copy_from_slice(&0x200u32.to_le_bytes());
    buf[s0 + 64..s0 + 68].copy_from_slice(&0x8000_0000u32.to_le_bytes());

    // Section 1: __const (flags = 0, NOT code — must never be rewritten!)
    let s1 = s0 + 80;
    buf[s1..s1 + 7].copy_from_slice(b"__const");
    buf[s1 + 16..s1 + 22].copy_from_slice(b"__TEXT");
    buf[s1 + 32..s1 + 40].copy_from_slice(&(vm_base + 0x400).to_le_bytes());
    buf[s1 + 40..s1 + 48].copy_from_slice(&((data_words.len() * 4) as u64).to_le_bytes());
    buf[s1 + 48..s1 + 52].copy_from_slice(&0x400u32.to_le_bytes());
    buf[s1 + 64..s1 + 68].copy_from_slice(&0u32.to_le_bytes());

    for (i, &w) in code_words.iter().enumerate() {
        buf[0x200 + i * 4..0x204 + i * 4].copy_from_slice(&w.to_le_bytes());
    }
    for (i, &w) in data_words.iter().enumerate() {
        buf[0x400 + i * 4..0x404 + i * 4].copy_from_slice(&w.to_le_bytes());
    }
    buf
}

#[test]
fn dsc_multi_subcache_slide_v3_v5_and_arm64e_rewrite() {
    let tmp = tempfile::tempdir().unwrap();
    let src_dir = tmp.path().join("src");
    let out_dir = tmp.path().join("out");
    fs::create_dir_all(&src_dir).unwrap();

    let main_uuid: [u8; 16] = [0xAA; 16];
    let sub1_uuid: [u8; 16] = [0xBB; 16];
    let region_base: u64 = 0x1_8000_0000;

    // Sample arm64e instructions to test every rewrite category
    let code_words: Vec<u32> = vec![
        0xD503_233F, // PACIASP -> NOP
        0xD503_23BF, // AUTIASP -> NOP
        0xDAC1_43E0, // XPACI X0 -> AND X0, X0, #0x0000_FFFF_FFFF_FFFF
        0x9AC3_3041, // PACGA X1, X2, X3 -> MOVZ X1, #0
        0xD71F_0909, // BRAA X8, X9 -> BR X8
        0xD73F_094B, // BLRAA X10, X11 -> BLR X10
        0xD65F_0BFF, // RETAA -> RET
        0xF820_2420, // LDRAA X0, [X1, #16] (S=0, imm9=2, W=0) -> LDR X0, [X1, #16] (0xF940_0820)
        0xF824_0C62, // LDRAA X2, [X3, #512]! (S=0, imm9=64, W=1) -> SVC #0x4060 fallback
        0xD53B_D068, // MRS X8, TPIDRRO_EL0 -> SVC #(0x4000 | 8)
        0xD53B_D049, // MRS X9, TPIDR_EL0   -> SVC #(0x4020 | 9)
        0xD51B_D04A, // MSR TPIDR_EL0, X10  -> SVC #(0x4040 | 10)
        0xAA00_03E1, // MOV X1, X0 (ordinary instruction, untouched)
    ];

    // Put the exact same bit patterns in __const to verify non-code sections are NEVER touched!
    let data_words = code_words.clone();

    // --- Build Main Cache (3 pages: 0=header+text, 1=DATA with Slide V3, 2=Slide V3 info) ---
    let mut main_buf = vec![0u8; PAGE * 3];
    main_buf[0..16].copy_from_slice(b"dyld_v1  arm64e\0");
    main_buf[0x10..0x14].copy_from_slice(&0x200u32.to_le_bytes()); // mappingOffset
    main_buf[0x14..0x18].copy_from_slice(&2u32.to_le_bytes()); // mappingCount
    main_buf[0x18..0x1C].copy_from_slice(&0x300u32.to_le_bytes()); // imagesOffset
    main_buf[0x1C..0x20].copy_from_slice(&1u32.to_le_bytes()); // imagesCount = 1
    main_buf[0x20..0x28].copy_from_slice(&region_base.to_le_bytes());
    main_buf[0x58..0x68].copy_from_slice(&main_uuid);
    // mappingWithSlideOffset = 0x200, count = 2
    main_buf[0x138..0x13C].copy_from_slice(&0x200u32.to_le_bytes());
    main_buf[0x13C..0x140].copy_from_slice(&2u32.to_le_bytes());
    // subCacheArrayOffset = 0x280, count = 1 (v2 entry: 56 bytes) at standard offset 0x188/0x18C
    main_buf[0x188..0x18C].copy_from_slice(&0x280u32.to_le_bytes());
    main_buf[0x18C..0x190].copy_from_slice(&1u32.to_le_bytes());

    // Mapping 0: TEXT (file 0..PAGE, vm region_base..+PAGE, no slide)
    write_mapping(&mut main_buf, 0x200, region_base, PAGE as u64, 0, 0, 0);
    // Mapping 1: DATA (file PAGE..2*PAGE, vm region_base+PAGE, slide V3 at file 2*PAGE)
    write_mapping(
        &mut main_buf,
        0x200 + 56,
        region_base + PAGE as u64,
        PAGE as u64,
        PAGE as u64,
        (PAGE * 2) as u64,
        64,
    );

    // Subcache entry 0 at 0x280 (v2: uuid + cacheVMOffset + ".01")
    main_buf[0x280..0x290].copy_from_slice(&sub1_uuid);
    main_buf[0x290..0x298].copy_from_slice(&((PAGE * 2) as u64).to_le_bytes());
    main_buf[0x298..0x29B].copy_from_slice(b".01");

    // Image entry 0 at 0x300 -> Mach-O at file offset 0x1000 (vm region_base + 0x1000)
    let macho_vm = region_base + 0x1000;
    main_buf[0x300..0x308].copy_from_slice(&macho_vm.to_le_bytes());
    main_buf[0x318..0x31C].copy_from_slice(&0x340u32.to_le_bytes());
    main_buf[0x340..0x35B].copy_from_slice(b"/usr/lib/libSystem.B.dylib\0");

    let macho = build_mini_macho(macho_vm, &code_words, &data_words);
    main_buf[0x1000..0x1000 + macho.len()].copy_from_slice(&macho);

    // Page 1 (DATA): Two chained V3 pointers:
    // Slot 0 (offset 0x10): Auth pointer (bit 63=1, delta=2 -> next at 0x20, offsetFromBase=0x1234, diversity/PAC bits in 32..50)
    let v3_auth: u64 = (1u64 << 63) | (2u64 << 51) | (0xBEEFu64 << 32) | 0x0000_1234;
    // Slot 1 (offset 0x20): Plain pointer (bit 63=0, delta=0, target=0x1_8000_5678)
    let v3_plain: u64 = 0x1_8000_5678;
    main_buf[PAGE + 0x10..PAGE + 0x18].copy_from_slice(&v3_auth.to_le_bytes());
    main_buf[PAGE + 0x20..PAGE + 0x28].copy_from_slice(&v3_plain.to_le_bytes());

    // Page 2: Slide Info V3 header
    let s3 = PAGE * 2;
    main_buf[s3..s3 + 4].copy_from_slice(&3u32.to_le_bytes()); // version 3
    main_buf[s3 + 4..s3 + 8].copy_from_slice(&(PAGE as u32).to_le_bytes());
    main_buf[s3 + 8..s3 + 12].copy_from_slice(&1u32.to_le_bytes()); // 1 page
    main_buf[s3 + 16..s3 + 24].copy_from_slice(&region_base.to_le_bytes()); // auth_value_add
    main_buf[s3 + 24..s3 + 26].copy_from_slice(&0x10u16.to_le_bytes()); // page_starts[0] = 0x10

    let main_path = src_dir.join("dyld_shared_cache_arm64e");
    fs::write(&main_path, &main_buf).unwrap();

    // --- Build Subcache .01 (3 pages: 0=header, 1=DATA with Slide V5, 2=Slide V5 info) ---
    let mut sub_buf = vec![0u8; PAGE * 3];
    sub_buf[0..16].copy_from_slice(b"dyld_v1  arm64e\0");
    sub_buf[0x10..0x14].copy_from_slice(&0x200u32.to_le_bytes());
    sub_buf[0x14..0x18].copy_from_slice(&1u32.to_le_bytes());
    sub_buf[0x58..0x68].copy_from_slice(&sub1_uuid);
    sub_buf[0x138..0x13C].copy_from_slice(&0x200u32.to_le_bytes());
    sub_buf[0x13C..0x140].copy_from_slice(&1u32.to_le_bytes());

    write_mapping(
        &mut sub_buf,
        0x200,
        region_base + (PAGE * 2) as u64,
        PAGE as u64,
        PAGE as u64,
        (PAGE * 2) as u64,
        64,
    );

    // Page 1 (DATA): Slide V5 auth pointer at 0x08 -> delta=1 -> plain pointer at 0x10
    // V5 auth: auth[63]=1, next[62:52]=1, diversity[49:34]=0x1337, runtimeOffset[33:0]=0x2200
    let v5_auth: u64 = (1u64 << 63) | (1u64 << 52) | (0x1337u64 << 34) | 0x2200;
    // V5 regular: auth[63]=0, next[62:52]=0, runtimeOffset[33:0]=0x3300
    let v5_plain: u64 = 0x3300;
    sub_buf[PAGE + 0x08..PAGE + 0x10].copy_from_slice(&v5_auth.to_le_bytes());
    sub_buf[PAGE + 0x10..PAGE + 0x18].copy_from_slice(&v5_plain.to_le_bytes());

    // Page 2: Slide Info V5 header
    let s5 = PAGE * 2;
    sub_buf[s5..s5 + 4].copy_from_slice(&5u32.to_le_bytes());
    sub_buf[s5 + 4..s5 + 8].copy_from_slice(&(PAGE as u32).to_le_bytes());
    sub_buf[s5 + 8..s5 + 12].copy_from_slice(&1u32.to_le_bytes());
    sub_buf[s5 + 16..s5 + 24].copy_from_slice(&region_base.to_le_bytes()); // value_add
    sub_buf[s5 + 24..s5 + 26].copy_from_slice(&0x08u16.to_le_bytes());

    fs::write(src_dir.join("dyld_shared_cache_arm64e.01"), &sub_buf).unwrap();

    // --- Execute prepare_shared_cache ---
    let rep = prepare_shared_cache(&main_path, &out_dir).expect("prepare_shared_cache");
    assert_eq!(rep.subcaches.len(), 2);
    assert_eq!(rep.total_rebased_pointers, 4); // 2 in V3 + 2 in V5
    assert_eq!(rep.rewrite_stats.pac_rewritten, 9);
    assert_eq!(rep.rewrite_stats.tls_rewritten, 3);
    assert_eq!(rep.rewrite_stats.ldraa_fallback_svcs, 1);

    // 1. Verify Slide V3 pointers resolved cleanly with PAC bits stripped
    let out_main = fs::read(out_dir.join("dyld_shared_cache_arm64e")).unwrap();
    let p_v3_auth = u64::from_le_bytes(out_main[PAGE + 0x10..PAGE + 0x18].try_into().unwrap());
    let p_v3_plain = u64::from_le_bytes(out_main[PAGE + 0x20..PAGE + 0x28].try_into().unwrap());
    assert_eq!(p_v3_auth, region_base + 0x1234);
    assert_eq!(p_v3_plain, 0x1_8000_5678);

    // 2. Verify Slide V5 pointers in .01 subcache resolved cleanly with PAC bits stripped
    let out_sub = fs::read(out_dir.join("dyld_shared_cache_arm64e.01")).unwrap();
    let p_v5_auth = u64::from_le_bytes(out_sub[PAGE + 0x08..PAGE + 0x10].try_into().unwrap());
    let p_v5_plain = u64::from_le_bytes(out_sub[PAGE + 0x10..PAGE + 0x18].try_into().unwrap());
    assert_eq!(p_v5_auth, region_base + 0x2200);
    assert_eq!(p_v5_plain, region_base + 0x3300);

    // 3. Verify __TEXT,__text instructions match exact Phase 1 -> Phase 2 contract
    let expected_code: Vec<u32> = vec![
        A64_NOP,
        A64_NOP,
        encode_and_strip_top16(0),
        0xD280_0001, // MOVZ X1, #0
        0xD61F_0100, // BR X8
        0xD63F_0140, // BLR X10
        A64_RET_X30,
        0xF940_0820, // LDR X0, [X1, #16]
        encode_svc(SVC_IMM_LDRAA_FALLBACK),
        encode_svc(SVC_IMM_MRS_TPIDRRO_BASE | 8),
        encode_svc(SVC_IMM_MRS_TPIDR_BASE | 9),
        encode_svc(SVC_IMM_MSR_TPIDR_BASE | 10),
        0xAA00_03E1, // untouched MOV X1, X0
    ];
    for (i, &exp) in expected_code.iter().enumerate() {
        let off = 0x1000 + 0x200 + i * 4;
        let actual = u32::from_le_bytes(out_main[off..off + 4].try_into().unwrap());
        assert_eq!(actual, exp, "code instruction {i} mismatch");
    }

    // 4. Verify __TEXT,__const (non-code data) was NEVER modified!
    for (i, &orig) in data_words.iter().enumerate() {
        let off = 0x1000 + 0x400 + i * 4;
        let actual = u32::from_le_bytes(out_main[off..off + 4].try_into().unwrap());
        assert_eq!(actual, orig, "non-code constant word {i} was corrupted!");
    }

    // 5. Verify cache_patches.bin roundtrip
    let patches = read_cache_patches(out_dir.join("cache_patches.bin")).unwrap();
    assert_eq!(patches.len(), 12);
}

fn write_mapping(
    buf: &mut [u8],
    off: usize,
    addr: u64,
    size: u64,
    file_off: u64,
    slide_off: u64,
    slide_size: u64,
) {
    buf[off..off + 8].copy_from_slice(&addr.to_le_bytes());
    buf[off + 8..off + 16].copy_from_slice(&size.to_le_bytes());
    buf[off + 16..off + 24].copy_from_slice(&file_off.to_le_bytes());
    buf[off + 24..off + 32].copy_from_slice(&slide_off.to_le_bytes());
    buf[off + 32..off + 40].copy_from_slice(&slide_size.to_le_bytes());
}
