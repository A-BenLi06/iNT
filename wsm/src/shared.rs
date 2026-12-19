//! Pagefile-backed Win32 sections shared by Mach messages and worker page tables.
use crate::vm::{GUEST_PAGE_MASK, GUEST_VA_MAX, GUEST_VA_MIN};
use std::io;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use windows_sys::Win32::Foundation::{ERROR_ALREADY_EXISTS, GetLastError, INVALID_HANDLE_VALUE};
use windows_sys::Win32::System::Memory::{
    CreateFileMappingW, FILE_MAP_READ, FILE_MAP_WRITE, MEMORY_MAPPED_VIEW_ADDRESS, MapViewOfFile,
    OpenFileMappingW, PAGE_READWRITE, UnmapViewOfFile,
};

const ACCESS: u32 = FILE_MAP_READ | FILE_MAP_WRITE;

/// One process-local reference to a named section. Names are sent only over
/// the session transport, never in guest-visible Mach messages.
pub struct SharedMapping {
    name: String,
    len: usize,
    view: MEMORY_MAPPED_VIEW_ADDRESS,
    _section: OwnedHandle,
}

// A section and its view are process-wide. The view is stable until Drop.
// Never construct a Rust slice over memory another worker can mutate.
unsafe impl Send for SharedMapping {}
unsafe impl Sync for SharedMapping {}

fn padded_len(size: usize) -> Result<usize, String> {
    if size == 0 || size as u64 > GUEST_VA_MAX - GUEST_VA_MIN {
        return Err("invalid shared mapping size".into());
    }
    Ok((size + GUEST_PAGE_MASK as usize) & !(GUEST_PAGE_MASK as usize))
}

impl SharedMapping {
    pub fn create(size: usize) -> Result<Self, String> {
        Self::create_backed(INVALID_HANDLE_VALUE, size)
    }

    pub(crate) fn from_file(file: &std::fs::File) -> Result<Self, String> {
        let size = file.metadata().map_err(|e| e.to_string())?.len() as usize;
        Self::create_backed(file.as_raw_handle(), size)
    }

    fn create_backed(
        file: windows_sys::Win32::Foundation::HANDLE,
        size: usize,
    ) -> Result<Self, String> {
        let padded = padded_len(size)?;
        let mut nonce = [0u8; 16];
        getrandom::fill(&mut nonce).map_err(|e| format!("section name RNG: {e}"))?;
        let name = format!(r"Local\wsm-{size:x}-{:032x}", u128::from_le_bytes(nonce));
        let wide: Vec<_> = name.encode_utf16().chain([0]).collect();
        let handle = unsafe {
            CreateFileMappingW(
                file,
                std::ptr::null(),
                PAGE_READWRITE,
                (padded >> 32) as u32,
                padded as u32,
                wide.as_ptr(),
            )
        };
        if handle.is_null() {
            return Err(format!(
                "CreateFileMappingW: {}",
                io::Error::last_os_error()
            ));
        }
        let exists = unsafe { GetLastError() } == ERROR_ALREADY_EXISTS;
        let section = unsafe { OwnedHandle::from_raw_handle(handle) };
        if exists {
            return Err("shared mapping name collision".into());
        }
        Self::map(section, name, size, padded)
    }

    pub fn open(name: &str, size: usize) -> Result<Self, String> {
        let padded = padded_len(size)?;
        let prefix = format!(r"Local\wsm-{size:x}-");
        if !name
            .strip_prefix(&prefix)
            .is_some_and(|s| s.len() == 32 && s.bytes().all(|b| b.is_ascii_hexdigit()))
        {
            return Err("invalid shared mapping name or length".into());
        }
        let wide: Vec<_> = name.encode_utf16().chain([0]).collect();
        let handle = unsafe { OpenFileMappingW(ACCESS, 0, wide.as_ptr()) };
        if handle.is_null() {
            return Err(format!("OpenFileMappingW: {}", io::Error::last_os_error()));
        }
        let section = unsafe { OwnedHandle::from_raw_handle(handle) };
        Self::map(section, name.to_owned(), size, padded)
    }

    fn map(section: OwnedHandle, name: String, len: usize, padded: usize) -> Result<Self, String> {
        let view = unsafe { MapViewOfFile(section.as_raw_handle(), ACCESS, 0, 0, padded) };
        if view.Value.is_null() {
            return Err(format!("MapViewOfFile: {}", io::Error::last_os_error()));
        }
        Ok(Self {
            name,
            len,
            view,
            _section: section,
        })
    }

    pub fn name(&self) -> &str {
        &self.name
    }

    pub fn len(&self) -> usize {
        self.len
    }

    pub fn is_empty(&self) -> bool {
        self.len == 0
    }

    /// Every page, including a partially filled last page, has 16 KiB of storage.
    pub(crate) fn page_ptr(&self, offset: usize) -> *mut u8 {
        assert!(offset < self.len && offset & GUEST_PAGE_MASK as usize == 0);
        unsafe { self.view.Value.cast::<u8>().add(offset) }
    }
}

impl Drop for SharedMapping {
    fn drop(&mut self) {
        unsafe { UnmapViewOfFile(self.view) };
        // OwnedHandle releases the section after this view is gone.
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::vm::{
        GUEST_PAGE_SHIFT, GUEST_PAGE_SIZE as PAGE, PROT_EXEC, PROT_NONE, PROT_READ, PROT_WRITE,
        VmSpace,
    };
    use std::sync::Arc;

    const RW: u32 = PROT_READ | PROT_WRITE;
    const A: u64 = GUEST_VA_MIN;
    const B: u64 = A + 4 * PAGE;
    const C: u64 = B + 4 * PAGE;

    #[test]
    fn shared_pages_preserve_remaps_and_release_after_last_unmap() {
        let mut sender = VmSpace::new();
        sender.map_anon_fixed(A, 2 * PAGE, RW, RW).unwrap();
        sender.remap(A, B, PAGE, false).unwrap();
        sender.protect(B, PAGE, PROT_READ).unwrap();
        assert!(sender.write_u32(A, 42));
        let len = (2 * PAGE) as usize;
        let section = Arc::new(SharedMapping::create(len).unwrap());
        let name = section.name().to_owned();
        sender.export_shared(A, len, section, true).unwrap();
        assert_eq!(sender.shared_mapping(A, len).unwrap().name(), name);
        assert!(sender.shared_mapping(A, len / 2).is_none());
        let mut receiver = VmSpace::new();
        let view = Arc::new(SharedMapping::open(&name, len).unwrap());
        let dst = receiver.import_shared(view).unwrap();
        assert_eq!(receiver.read_u32(dst), Some(42));
        assert!(receiver.write_u32(dst, 17));
        assert_eq!(sender.read_u32(B), Some(17));
        assert!(!sender.write_u32(B, 55));
        assert!(sender.write_u64(A + PAGE - 4, u64::MAX));
        assert_eq!(receiver.read_u64(dst + PAGE - 4), Some(u64::MAX));
        assert!(receiver.protect(dst, PAGE, PROT_EXEC).is_err());
        receiver.remap(dst, C, PAGE, false).unwrap();
        assert!(receiver.write_u32(C, 19));
        let fast = unsafe {
            *sender
                .page_table_ptr()
                .add((A >> GUEST_PAGE_SHIFT) as usize)
        };
        assert!(!fast.is_null());
        assert_eq!(unsafe { fast.cast::<u32>().read() }, 19);
        drop(receiver);
        sender.unmap(A, 2 * PAGE);
        assert_eq!(sender.read_u32(B), Some(19));
        assert!(SharedMapping::open(&name, len).is_ok());
        sender.unmap(B, PAGE);
        assert!(SharedMapping::open(&name, len).is_err());
    }

    #[test]
    fn unaligned_ool_is_a_snapshot_with_zero_padding_and_checked_access() {
        let mut vm = VmSpace::new();
        vm.map_anon_fixed(A, 2 * PAGE, RW, RW).unwrap();
        let base = A + PAGE - 2;
        assert!(vm.guest_write_bytes(base - 1, b"_data_SECRET"));
        let section = Arc::new(SharedMapping::create(4).unwrap());
        assert!(SharedMapping::create(0).is_err());
        assert!(SharedMapping::create(usize::MAX).is_err());
        assert!(SharedMapping::open(section.name(), 3).is_err());
        assert!(SharedMapping::open("Local\\foreign", 4).is_err());
        vm.protect(A + PAGE, PAGE, PROT_NONE).unwrap();
        assert!(vm.export_shared(base, 4, section.clone(), true).is_err());
        vm.protect(A + PAGE, PAGE, RW).unwrap();
        vm.export_shared(base, 4, section.clone(), true).unwrap();
        let dst = vm.import_shared(section).unwrap();
        assert!(vm.write_u32(base, 123));
        let mut bytes = [1; 8];
        assert!(vm.guest_read_bytes(dst, &mut bytes));
        assert_eq!(&bytes, b"data\0\0\0\0");
    }

    #[test]
    fn remap_copies_shared_storage_and_validates_all_pages_before_overwriting() {
        let mut vm = VmSpace::new();
        let section = Arc::new(SharedMapping::create((PAGE * 2) as usize).unwrap());
        let src = vm.import_shared(section).unwrap();
        vm.protect(src + PAGE, PAGE, PROT_READ).unwrap();
        assert!(vm.write_u32(src, 42));
        assert_eq!(vm.remap(src, A, PAGE + 1, true), Ok((PROT_READ, RW)));
        assert!(vm.write_u32(src, 77));
        assert_eq!(vm.read_u32(A), Some(42));
        assert!(!vm.write_u32(A + PAGE, 88));
        assert_eq!(vm.remap(src, A, 3 * PAGE, false), Err(1));
        assert_eq!(vm.read_u32(A), Some(42));
        vm.protect(src + PAGE, PAGE, PROT_NONE).unwrap();
        assert_eq!(vm.remap(src, A, PAGE + 1, true), Err(2));
        assert_eq!(vm.read_u32(A), Some(42));
    }
}
