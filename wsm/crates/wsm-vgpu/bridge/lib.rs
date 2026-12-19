//! Minimal C ABI for WSM. The upstream Metal-shaped API remains private to
//! this DLL, including all allocations owned by the Rust 1.98.1 toolchain.
mod control;

use reims_vgpu_vulkan::{
    RtPlatform,
    core::{
        platform::{
            blit::{BlitCmd, BlitEncoder},
            command::{CommandBuffer, CommandQueue},
            device::GpuDevice,
            resource::Buffer,
            types::{CommandBufferStatus, MtlOrigin, MtlSize},
            values::TextureDesc,
        },
        raise::OnFault,
    },
    rt_platform::{RtBuffer, RtObj, RtQueue, RtTexture},
};
use std::sync::{Mutex, OnceLock};

static PLATFORM: OnceLock<RtPlatform> = OnceLock::new();
static CACHE: Mutex<Option<Target>> = Mutex::new(None);

struct Target {
    width: u32,
    height: u32,
    pitch: usize,
    queue: RtObj<RtQueue>,
    upload: RtObj<RtBuffer>,
    texture: RtObj<RtTexture>,
    readback: RtObj<RtBuffer>,
}

impl Target {
    fn new(width: u32, height: u32) -> Result<Self, i32> {
        let device = PLATFORM
            .get_or_init(RtPlatform::new)
            .system_default_device()
            .ok_or(2)?;
        let pitch = (width as usize * 4).next_multiple_of(256);
        let len = (pitch * height as usize) as u64;
        let shared = || {
            device
                .new_buffer_of_length(OnFault::Return, len, 0)
                .ok()
                .flatten()
                .ok_or(3)
        };
        let texture = device
            .new_texture_for_views(&TextureDesc {
                pixel_format: 80, // MTLPixelFormatBGRA8Unorm
                width: width.into(),
                height: height.into(),
                usage: 5,
                resource_options: Some(0x20), // MTLStorageModePrivate
                ..Default::default()
            })
            .ok_or(4)?;
        Ok(Self {
            width,
            height,
            pitch,
            texture,
            queue: device.new_command_queue().ok_or(5)?,
            upload: shared()?,
            readback: shared()?,
        })
    }

    fn blit(&self, stride: usize, input: &[u8], output: &mut [u8]) -> Result<(), i32> {
        let len = self.pitch * self.height as usize;
        let row = self.width as usize * 4;
        // SAFETY: the cache lock and synchronous completion of the preceding
        // submission exclude all other access. Only active pixels are copied.
        let upload =
            unsafe { std::slice::from_raw_parts_mut(self.upload.contents().as_ptr::<u8>(), len) };
        for (src, dst) in input
            .chunks_exact(stride)
            .zip(upload.chunks_exact_mut(self.pitch))
        {
            dst[..row].copy_from_slice(&src[..row]);
        }
        let on = OnFault::Return;
        let cb = self.queue.command_buffer(on).ok().flatten().ok_or(6)?;
        let enc = cb.blit_encoder(on).ok().flatten().ok_or(7)?;
        let size = MtlSize::new(self.width.into(), self.height.into(), 1);
        let ops = [
            BlitCmd::CopyBufferToTexture {
                source_buffer: &self.upload,
                source_offset: 0,
                source_bytes_per_row: self.pitch as u64,
                source_bytes_per_image: len as u64,
                source_size: size,
                destination_texture: &self.texture,
                destination_slice: 0,
                destination_level: 0,
                destination_origin: MtlOrigin::default(),
            },
            BlitCmd::CopyTextureToBuffer {
                source_texture: &self.texture,
                source_slice: 0,
                source_level: 0,
                source_origin: MtlOrigin::default(),
                source_size: size,
                destination_buffer: &self.readback,
                destination_offset: 0,
                destination_bytes_per_row: self.pitch as u64,
                destination_bytes_per_image: len as u64,
            },
            BlitCmd::EndEncoding,
        ];
        for op in ops {
            if !enc.encode(on, op).is_ok_and(|r| r.recorded()) {
                return Err(8);
            }
        }
        cb.commit(on).map_err(|_| 9)?;
        cb.wait_until_completed(on).map_err(|_| 10)?;
        if cb.status() != CommandBufferStatus::COMPLETED {
            eprintln!("reims-vgpu command buffer error {:?}", cb.error());
            return Err(11);
        }
        // SAFETY: readback is a shared buffer of len bytes owned by this
        // target. No command is pending and the cache is still locked.
        let readback =
            unsafe { std::slice::from_raw_parts(self.readback.contents().as_ptr::<u8>(), len) };
        for (src, dst) in readback
            .chunks_exact(self.pitch)
            .zip(output.chunks_exact_mut(stride))
        {
            dst[..row].copy_from_slice(&src[..row]);
        }
        Ok(())
    }
}

/// # Safety
/// The two pointers must denote disjoint buffers of at least stride * height
/// bytes, valid for this synchronous call. Output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wsm_reims_bgra_v1(
    width: u32,
    height: u32,
    stride: u32,
    input: *const u8,
    output: *mut u8,
) -> i32 {
    let len = stride as usize * height as usize;
    if input.is_null()
        || output.is_null()
        || !(1..=16384).contains(&width)
        || !(1..=16384).contains(&height)
        || stride < width * 4
        || len > 256 * 1024 * 1024
    {
        return 1;
    }
    std::panic::catch_unwind(|| {
        // SAFETY: guaranteed by the ABI contract above.
        let input = unsafe { std::slice::from_raw_parts(input, len) };
        let output = unsafe { std::slice::from_raw_parts_mut(output, len) };
        let mut cache = CACHE.lock().map_err(|_| 12)?;
        let changed = cache
            .as_ref()
            .is_none_or(|t| (t.width, t.height) != (width, height));
        if changed {
            *cache = None;
            *cache = Some(Target::new(width, height)?);
        }
        let result = cache.as_ref().unwrap().blit(stride as usize, input, output);
        if result.is_err() {
            *cache = None; // Never reuse a buffer after an incomplete submission.
        } else if changed {
            eprintln!("reims-vgpu Vulkan BGRA8 {width}x{height} upload and readback completed");
        }
        result
    })
    .unwrap_or(Err(12))
    .err()
    .unwrap_or(0)
}
