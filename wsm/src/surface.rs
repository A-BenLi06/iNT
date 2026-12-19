//! Layout and lifetime of an IOSurface in one WSM session.
//! All offsets and row strides are in bytes, including alignment padding.
use crate::{ipc::Client, shared::SharedMapping};
use serde::{Deserialize, Serialize};
use std::sync::Arc;

/// Produced by sessiond only after both the Vulkan and DXGI calls succeed.
#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct Presentation {
    pub serial: u64,
    pub producer_pid: u32,
    pub image: String,
    pub surface: u32,
    pub width: u32,
    pub height: u32,
    /// At least two different RGB values in the presented desktop.
    /// This excludes a solid black boot frame and ignores alpha padding.
    pub nonuniform: bool,
    /// Count all nonuniform desktop presents in this session, including
    /// intermediate frames that a polling observer might miss.
    pub nonuniform_count: u64,
    /// RGB variation cannot be confined to a single 256×256 rectangle
    /// over a solid background. This excludes one software cursor.
    pub widespread: bool,
    /// Session total of such desktop presents, including those between polls.
    pub widespread_count: u64,
}

/// Last accepted IOMobileFramebuffer cursor layer, independently sequenced
/// from desktop frames. Describes the guest swap, including updates queued
/// before the first desktop. No coordinates are inferred from host input.
#[derive(Clone, Copy, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct CursorPresentation {
    pub serial: u64,
    pub producer_pid: u32,
    /// Zero means the guest hid the cursor.
    pub surface: u32,
    /// Guest destination [x, y, width, height] if supplied by SwapEnd.
    pub destination: Option<[i32; 4]>,
}

pub const BGRA: u32 = u32::from_be_bytes(*b"BGRA");
pub const B3A8: u32 = u32::from_be_bytes(*b"b3a8");

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Plane {
    pub width: u32,
    pub height: u32,
    pub stride: u32,
    pub offset: u32,
    pub bytes_per_element: u32,
}

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct SurfaceDesc {
    pub format: u32,
    /// Optional total allocation requested by the guest, including trailing padding.
    pub alloc_size: Option<u32>,
    pub planes: Vec<Plane>,
}

impl SurfaceDesc {
    pub fn bgra(width: u32, height: u32) -> Self {
        Self {
            format: BGRA,
            alloc_size: None,
            planes: vec![Plane {
                width,
                height,
                stride: width.saturating_mul(4),
                offset: 0,
                bytes_per_element: 4,
            }],
        }
    }

    /// Retain unfamiliar formats for diagnosis. Only the display backend
    /// decides which layouts can be presented.
    pub fn allocation_size(&self) -> Option<usize> {
        if self.planes.is_empty() || self.planes.len() > 8 {
            return None;
        }
        if self.format == BGRA && (self.planes.len() != 1 || self.planes[0].bytes_per_element != 4)
        {
            return None;
        }
        let mut size = 0;
        for p in &self.planes {
            if p.width == 0
                || p.height == 0
                || p.bytes_per_element == 0
                || p.stride < p.width.checked_mul(p.bytes_per_element)?
                || p.offset < size
            {
                return None;
            }
            size = p.offset.checked_add(p.stride.checked_mul(p.height)?)?;
        }
        let allocated = self.alloc_size.unwrap_or(size);
        (size..=256 * 1024 * 1024)
            .contains(&allocated)
            .then_some(allocated as usize)
    }
}

/// A local Win32 view. Each create or lookup also holds a session reference
/// until the caller invokes Client::release_surface or disconnects.
pub struct Surface {
    pub id: u32,
    pub desc: SurfaceDesc,
    pub mapping: Arc<SharedMapping>,
    pub state: Arc<SharedMapping>,
}

/// Exclusive lease on a committed image. Dropping the lease acknowledges
/// presentation and wakes a producer waiting to reuse this surface.
pub struct Frame<'a> {
    pub id: u32,
    pub desc: SurfaceDesc,
    pub producer_pid: u32,
    pub serial: u64,
    pub(crate) mapping: SharedMapping,
    pub(crate) client: &'a mut Client,
}

impl Frame<'_> {
    pub fn len(&self) -> usize {
        self.mapping.len()
    }

    pub fn is_empty(&self) -> bool {
        self.mapping.is_empty()
    }

    pub fn copy_pixels(&self, dest: &mut [u8]) -> Result<(), u32> {
        if dest.len() != self.len() {
            return Err(4);
        }
        // The section is a committed snapshot inaccessible to guest writers.
        // Its view is valid for the entire lease, including the final row.
        unsafe {
            std::ptr::copy_nonoverlapping(self.mapping.page_ptr(0), dest.as_mut_ptr(), dest.len());
        }
        Ok(())
    }
}
