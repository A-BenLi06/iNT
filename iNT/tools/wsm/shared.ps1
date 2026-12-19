#requires -Version 7.0
# SPDX-License-Identifier: GPL-3.0-only

# Apply once to the fresh pages.rs copy. Process owns the Windows view and
# keeps each alias alive until after VmSpace::unmap clears its JIT entry.
function Enable-WsmShared([Parameter(Mandatory)][string]$Path) {
    Update-Dependency $Path 'pub enum PageBacking {' @'
pub enum PageBacking {
    /// Non-owning data page. Never form a Rust slice over shared storage.
    HostView(*mut u8),
'@
    Update-Dependency $Path 'match &self.backing {' @'
match &self.backing {
            PageBacking::HostView(ptr) => Some((ptr.cast_const(), GUEST_PAGE_SIZE as usize)),
'@
    Update-Dependency $Path 'if let PageBacking::Anon(ref p) = self.backing {' @'
if let PageBacking::HostView(ptr) = self.backing {
                return ptr.cast();
            }
            if let PageBacking::Anon(ref p) = self.backing {
'@
    Update-Dependency $Path 'PageBacking::Anon(p) => AlignedPage16K::from_slice(p.as_slice()),' @'
PageBacking::HostView(_) => return None, // A shared page must never split.
            PageBacking::Anon(p) => AlignedPage16K::from_slice(p.as_slice()),
'@
    Update-Dependency $Path 'PageBacking::Anon(_) => unreachable!(),' 'PageBacking::Anon(_) | PageBacking::HostView(_) => unreachable!(),'

    # Both guest_write_bytes and write_bytes_force reach the same store.
    # Even a kernel write must not target a read-only Windows mapping.
    Update-Dependency $Path 'if let Some(PageEntry {' @'
if let Some(PageEntry { backing: PageBacking::HostView(ptr), prot, .. }) = self.pages.get(&vpn) {
                if *prot & PROT_WRITE == 0 { return false; }
                unsafe { std::ptr::copy_nonoverlapping(src.as_ptr().add(pos), ptr.add(off), step); }
            } else if let Some(PageEntry {
'@
    Update-Dependency $Path 'entry.prot = new_prot;' @'
if matches!(entry.backing, PageBacking::HostView(_)) && new_prot & !entry.max_prot != 0 {
                    return Err("protection exceeds host view permissions".into());
                }
                entry.prot = new_prot;
'@
    Update-Dependency $Path 'let aliased = PageEntry {' @'
if matches!(src_entry.backing, PageBacking::HostView(_)) && dst_prot & !src_entry.max_prot != 0 {
                return Err("alias exceeds host view permissions".into());
            }
            let aliased = PageEntry {
'@

    Add-Content -LiteralPath $Path -Encoding utf8 -Value @'

impl VmSpace {
    /// # Safety
    /// The caller must retain the full view with stable Windows protections
    /// until the last guest alias is unmapped or the VM stops accessing it.
    pub unsafe fn map_host_view(&mut self, base: u64, length: u64, prot: u32, view: *mut u8) -> bool {
        use windows_sys::Win32::System::Memory::{
            MEMORY_BASIC_INFORMATION, MEM_COMMIT, PAGE_READONLY, PAGE_READWRITE, VirtualQuery,
        };
        if view.is_null() || length == 0 || (base | length) & GUEST_PAGE_MASK != 0 ||
            base < GUEST_VA_MIN || base.checked_add(length).is_none_or(|end| end > GUEST_VA_MAX) {
            return false;
        }
        // A temporarily read-only Mach alias may still have RW backing.
        // Process checks the per-mapping Darwin maximum before changing it.
        let mut info = MEMORY_BASIC_INFORMATION::default();
        let n = unsafe { VirtualQuery(view.cast(), &mut info, std::mem::size_of::<MEMORY_BASIC_INFORMATION>()) };
        let offset = (view as usize).wrapping_sub(info.BaseAddress as usize);
        if n == 0 || info.State != MEM_COMMIT || length as usize > info.RegionSize.saturating_sub(offset) {
            return false;
        }
        let max_prot = match info.Protect {
            PAGE_READONLY => PROT_READ,
            PAGE_READWRITE => PROT_READ | PROT_WRITE,
            _ => return false,
        };
        if prot & !max_prot != 0 { return false; }
        for off in (0..length).step_by(GUEST_PAGE_SIZE as usize) {
            let vpn = (base + off) >> GUEST_PAGE_SHIFT;
            let entry = PageEntry {
                prot, max_prot, cow: false,
                backing: PageBacking::HostView(unsafe { view.add(off as usize) }),
            };
            let ptr = entry.fast_rw_ptr();
            self.pages.insert(vpn, entry);
            self.update_page_table_entry(vpn, ptr);
        }
        self.regions.insert(base, (length, prot, max_prot));
        self.pending_icache_invalidations.push((base, length));
        true
    }
}
'@
}
