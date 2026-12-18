use wsm::vm::{
    GUEST_PAGE_SIZE as PAGE, GUEST_VA_MIN as BASE, PROT_EXEC, PROT_NONE, PROT_READ, PROT_WRITE,
    VmSpace,
};

const RW: u32 = PROT_READ | PROT_WRITE;
const RX: u32 = PROT_READ | PROT_EXEC;
const ALL: u32 = RW | PROT_EXEC;
const ALIAS: u64 = BASE + 128 * PAGE;

#[test]
fn protect_rejects_holes_overflow_and_excess_rights_atomically() {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BASE, PAGE, PROT_READ, RW).unwrap();
    vm.take_icache_invalidations();
    let first = Some((BASE, PAGE, PROT_READ, RW));
    assert_eq!(vm.protect_with_maximum(BASE, PAGE + 1, RW, false), Err(1));
    assert_eq!(vm.protect_with_maximum(BASE, u64::MAX, RW, false), Err(1));
    assert_eq!(vm.query_region(BASE), first);
    assert!(vm.take_icache_invalidations().is_empty());

    vm.map_anon_fixed(BASE + PAGE, PAGE, PROT_NONE, PROT_NONE)
        .unwrap();
    vm.take_icache_invalidations();
    assert_eq!(vm.protect_with_maximum(BASE, PAGE + 1, RW, false), Err(2));
    assert_eq!(
        vm.protect_with_maximum(BASE, PAGE + 1, PROT_READ, true),
        Err(2)
    );
    assert!(vm.protect(BASE + PAGE, PAGE, RW).is_err());
    assert!(vm.map_anon_fixed(BASE, PAGE, RW, PROT_READ).is_err());
    assert!(vm.map_shared_alias(BASE, ALIAS, 2 * PAGE, RW).is_err());
    assert_eq!(vm.query_region(ALIAS), None);
    assert_eq!(vm.query_region(BASE), first);
    assert!(!vm.write_u32(BASE, 1));
    assert!(!vm.write_u32(BASE + PAGE, 1));
    assert!(vm.take_icache_invalidations().is_empty());
}

#[test]
fn lowering_maximum_only_revokes_permissions() {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BASE, PAGE, PROT_READ, ALL).unwrap();
    vm.protect_with_maximum(BASE, PAGE, RW, true).unwrap();
    assert_eq!(vm.query_region(BASE), Some((BASE, PAGE, PROT_READ, RW)));
    assert!(!vm.write_u32(BASE, 1));
    vm.protect(BASE, PAGE, RW).unwrap();
    assert!(vm.write_u32(BASE, 2));
    vm.protect_with_maximum(BASE, PAGE, PROT_READ, true)
        .unwrap();
    assert_eq!(vm.protect_with_maximum(BASE, PAGE, RW, true), Err(2));
    assert!(vm.protect(BASE, PAGE, RW).is_err());
    assert!(!vm.write_u32(BASE, 3));
    assert_eq!(vm.read_u32(BASE), Some(2));
}

#[test]
fn region_queries_follow_live_pages_across_holes_and_aliases() {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BASE, PAGE * 3, RW, ALL).unwrap();
    vm.map_shared_alias(BASE, ALIAS, PAGE, RX).unwrap();
    vm.unmap(BASE, PAGE);
    vm.protect(BASE + PAGE, PAGE, PROT_READ).unwrap();
    assert_eq!(
        vm.query_region(BASE),
        Some((BASE + PAGE, PAGE, PROT_READ, ALL))
    );
    vm.unmap(BASE + PAGE, 2 * PAGE);
    assert_eq!(vm.query_region(BASE), Some((ALIAS, PAGE, RX, ALL)));
    vm.unmap(ALIAS, PAGE);
    assert_eq!(vm.query_region(BASE), None);
}

#[test]
fn lazy_zero_aliases_share_bytes_without_sharing_protections() {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BASE, 65 * PAGE, RW, ALL).unwrap();
    vm.map_shared_alias(BASE, ALIAS, PAGE, RX).unwrap();
    assert!(vm.write_u32(BASE, 0xd503201f));
    assert_eq!(vm.fetch_code_u32(ALIAS), Some(0xd503201f));
    assert!(!vm.write_u32(ALIAS, 2));
    vm.protect(ALIAS, PAGE, RW).unwrap();
    assert!(vm.write_u32(ALIAS, 3));
    assert_eq!(vm.read_u32(BASE), Some(3));
    vm.unmap(BASE, PAGE);
    assert_eq!(vm.read_u32(ALIAS), Some(3));
}

#[test]
fn loader_can_initialize_lazy_rx_pages_without_granting_write_access() {
    let mut vm = VmSpace::new();
    vm.map_anon_fixed(BASE, 65 * PAGE, RX, RX).unwrap();
    assert_eq!(vm.fetch_code_u32(BASE), Some(0));
    assert!(vm.write_bytes_force(BASE, &0xd503201fu32.to_le_bytes()));
    assert_eq!(vm.fetch_code_u32(BASE), Some(0xd503201f));
    assert!(!vm.write_u32(BASE, 0));
    assert!(vm.protect(BASE, PAGE, RW).is_err());
}

#[cfg(windows)]
#[test]
fn file_cow_isolates_private_views_and_preserves_explicit_sharing() {
    use wsm::vm::MappedFile;
    let file =
        MappedFile::open_readonly(concat!(env!("CARGO_MANIFEST_DIR"), "/Cargo.toml")).unwrap();
    let original = u32::from_le_bytes(file.as_slice()[..4].try_into().unwrap());
    let mut vm = VmSpace::new();
    for base in [BASE, BASE + PAGE] {
        vm.map_file_fixed(base, PAGE, file.clone(), 0, RW, RW, true)
            .unwrap();
    }
    vm.map_shared_alias(BASE, ALIAS, PAGE, RW).unwrap();
    assert!(vm.write_u32(ALIAS, !original));
    assert_eq!(vm.read_u32(BASE), Some(!original));
    assert_eq!(vm.read_u32(BASE + PAGE), Some(original));
    assert!(vm.write_u32(BASE + PAGE, original ^ 1));
    assert_eq!(vm.read_u32(BASE + PAGE), Some(original ^ 1));
    assert_eq!(vm.read_u32(ALIAS), Some(!original));
    assert_eq!(&file.as_slice()[..4], &original.to_le_bytes());
}

#[test]
fn oversized_mapping_and_sparse_mask_do_not_wrap() {
    let mut vm = VmSpace::new();
    assert!(vm.map_anon_fixed(BASE, u64::MAX, RW, RW).is_err());
    assert!(vm.map_anon(0, u64::MAX, RW, false).is_err());
    assert!(vm.query_region(BASE).is_none());
    let mask = (1 << 28) | (1 << 16);
    let start = vm
        .map_anon_aligned(u64::MAX, PAGE, mask, RW, RW, false)
        .unwrap();
    assert_eq!(start & mask, 0);
    assert_eq!(vm.query_region(start), Some((start, PAGE, RW, RW)));
}
