//! Single producer for the process-wide reims control ring. Only the host
//! accelerator adapter accesses BAR 2 below RGFX_ALLOCATIONS_OFFSET.
use reims_vgpu::{GraphicsConfig, GraphicsDevice, GuestArch};
use reims_vgpu_graphics::wire::*;
use std::{
    collections::BTreeMap,
    sync::{
        Mutex,
        atomic::{AtomicU64, Ordering},
    },
    time::{Duration, Instant},
};
use zerocopy::{FromBytes, IntoBytes};

const DATA: u64 = RGFX_CONTROL_RING_DATA_SIZE as u64;
const HEADER: u64 = RGFX_RING_HEADER_SIZE as u64;
const WAIT: Duration = Duration::from_secs(10);
static RGFX: Mutex<Option<Accelerator>> = Mutex::new(None);
struct Accelerator {
    gpu: GraphicsDevice,
    features: [u32; 3],
    contexts: u32,
    // BAR offset to exclusive end and context. The kext normally owns
    // these grants, upstream accepts overlapping grants as replacements.
    grants: BTreeMap<u64, (u64, u32)>,
    seqno: u64,
}
fn words(values: &[u64]) -> Vec<u8> {
    values.as_bytes().to_vec()
}

impl Accelerator {
    fn new() -> Result<Self, i32> {
        let gpu = GraphicsDevice::new(GraphicsConfig {
            guest_arch: GuestArch::Arm64,
            headless_mode: Some((1280, 720)),
            ..Default::default()
        })
        .map_err(|e| {
            eprintln!("reims-vgpu device init failed {e:?}");
            -2
        })?;
        if gpu.mmio_read(RGFX_REG_MAGIC.into()) != RGFX_MAGIC
            || gpu.region_size() < RGFX_CONTEXT_ALLOCATIONS_OFFSET
            || gpu.region_base().is_null()
        {
            return Err(-3);
        }
        let features = [
            (RGFX_REG_FEATURES_LO, RGFX_REG_DRIVER_FEATURES_LO),
            (RGFX_REG_FEATURES_HI, RGFX_REG_DRIVER_FEATURES_HI),
            (RGFX_REG_FEATURES_EXT, RGFX_REG_DRIVER_FEATURES_EXT),
        ]
        .map(|(ro, rw)| {
            let mut offer = gpu.mmio_read(ro.into());
            if ro == RGFX_REG_FEATURES_HI {
                // This adapter grants BAR 2 blocks. No external memory pool
                // or per-context MMIO doorbell pages are installed.
                offer &= !((RGFX_FEATURE_POOL
                    | RGFX_FEATURE_PRIVATE_BLOCKS
                    | RGFX_FEATURE_POOL_ADDRESSES
                    | RGFX_FEATURE_DOORBELL_PAGES)
                    >> 32) as u32;
            }
            gpu.mmio_write(rw.into(), offer);
            gpu.mmio_read(rw.into())
        });
        gpu.mmio_write(RGFX_REG_STATUS.into(), RGFX_STATUS_DRIVER_READY);
        Ok(Self {
            gpu,
            features,
            contexts: 0,
            grants: BTreeMap::new(),
            seqno: 0,
        })
    }
    fn counter(&self, offset: u64) -> &AtomicU64 {
        // SAFETY: offsets here are aligned producer/consumer words in the
        // two fixed rings, held for the entire device lifetime.
        unsafe { AtomicU64::from_ptr(self.gpu.region_base().add(offset as usize).cast()) }
    }
    fn read(&self, offset: u64, len: usize) -> Vec<u8> {
        // SAFETY: immutable device info or a published, unconsumed record.
        unsafe {
            std::slice::from_raw_parts(self.gpu.region_base().add(offset as usize), len).to_vec()
        }
    }
    fn write(&self, count: u64, src: &[u8]) {
        let offset = RGFX_CONTROL_SUBMIT_OFFSET + HEADER + (count % DATA);
        // SAFETY: the caller owns the free contiguous span up to publication.
        unsafe {
            std::ptr::copy_nonoverlapping(
                src.as_ptr(),
                self.gpu.region_base().add(offset as usize),
                src.len(),
            );
        }
    }
    fn publish(&self, count: u64) {
        self.counter(RGFX_CONTROL_SUBMIT_OFFSET)
            .store(count, Ordering::SeqCst);
        self.gpu
            .mmio_write(RGFX_REG_DOORBELL.into(), RGFX_CONTROL_RING_ID);
    }
    fn wait_free(&self, count: u64, len: u64, deadline: Instant) -> Result<(), i32> {
        while count.wrapping_sub(
            self.counter(RGFX_CONTROL_SUBMIT_OFFSET + 64)
                .load(Ordering::Acquire),
        ) > DATA - len
        {
            if Instant::now() >= deadline {
                return Err(-6);
            }
            std::thread::yield_now();
        }
        Ok(())
    }
    fn reply(&self, seq: u64, deadline: Instant) -> Result<Vec<u8>, i32> {
        let base = RGFX_CONTROL_COMPLETE_OFFSET;
        let consumer = self.counter(base + 64);
        loop {
            if Instant::now() >= deadline {
                return Err(-7);
            }
            let count = consumer.load(Ordering::Relaxed);
            let used = self
                .counter(base)
                .load(Ordering::Acquire)
                .wrapping_sub(count);
            if used == 0 {
                std::thread::yield_now();
                continue;
            }
            if !(8..=DATA).contains(&used) {
                return Err(-8);
            }
            let pos = base + HEADER + count % DATA;
            let head = self.read(pos, 8);
            let size = u32::from_le_bytes(head[4..8].try_into().unwrap()) as u64;
            if size < 8 || size % 8 != 0 || size > used || size > DATA - count % DATA {
                return Err(-8);
            }
            let message = self.read(pos, size as usize);
            consumer.store(count.wrapping_add(size), Ordering::Release);
            if message[0..4] == RGFX_MSG_PAD.to_le_bytes() {
                continue;
            }
            if message.get(8..16) == Some(seq.to_le_bytes().as_slice()) {
                return Ok(message);
            }
        }
    }
    fn send(&mut self, mut data: Vec<u8>, answered: bool) -> Result<Vec<u8>, i32> {
        let guest_seq: [u8; 8] = data[8..16].try_into().unwrap();
        self.seqno = self.seqno.checked_add(1).ok_or(-5)?;
        data[8..16].copy_from_slice(&self.seqno.to_le_bytes());
        let len = data.len() as u64;
        let deadline = Instant::now() + WAIT;
        let mut count = self
            .counter(RGFX_CONTROL_SUBMIT_OFFSET)
            .load(Ordering::Relaxed);
        let tail = DATA - count % DATA;
        if tail < len {
            self.wait_free(count, tail, deadline)?;
            self.write(count, [RGFX_MSG_PAD, tail as u32].as_bytes());
            count = count.wrapping_add(tail);
            self.publish(count);
        }
        self.wait_free(count, len, deadline)?;
        self.write(count, &data);
        self.publish(count.wrapping_add(len));
        if !answered {
            return Ok(vec![]);
        }
        let mut answer = self.reply(self.seqno, deadline)?;
        answer[8..16].copy_from_slice(&guest_seq);
        Ok(answer)
    }
    fn command(&mut self, id: u32, data: &[u8]) -> Result<Vec<u8>, i32> {
        let (header, _) = RgfxMsgHeader::read_from_prefix(data).map_err(|_| -1)?;
        if header.size as usize != data.len() || data.len() % 8 != 0 || data.len() > DATA as usize {
            return Err(-1);
        }
        let kind = header.r#type;
        let answered = match kind {
            RGFX_CMD_GET_DISPLAYS
            | RGFX_CMD_SET_SCANOUT
            | RGFX_CMD_SET_CURSOR
            | RGFX_CMD_SET_DISPLAY_POWER
            | RGFX_CMD_SET_DISPLAY_RATE => true,
            RGFX_CMD_MOVE_CURSOR
            | RGFX_CMD_DISPLAY_BOUNDS
            | RGFX_CMD_CURSOR_COLOR
            | RGFX_CMD_DISPLAY_COLOR => false,
            RGFX_CMD_BLOCK_GRANT
            | RGFX_CMD_BLOCK_SHARE
            | RGFX_CMD_BLOCK_RELEASE
            | RGFX_CMD_RESOURCE_ID_CHUNK
            | RGFX_CMD_RESOURCE_ID_SMALL_CHUNK => {
                if data.get(16..20) != Some(id.to_le_bytes().as_slice()) {
                    return Err(-1);
                }
                if matches!(
                    kind,
                    RGFX_CMD_BLOCK_GRANT | RGFX_CMD_BLOCK_SHARE | RGFX_CMD_BLOCK_RELEASE
                ) {
                    let block = RgfxBlockGrant::read_from_bytes(data).map_err(|_| -1)?;
                    let end = block.offset.checked_add(block.size).ok_or(-1)?;
                    if block.offset < RGFX_CONTEXT_ALLOCATIONS_OFFSET
                        || block.size == 0
                        || end > self.gpu.region_size() - RGFX_CURSOR_SPAN
                    {
                        return Err(-1);
                    }
                    if kind != RGFX_CMD_BLOCK_RELEASE {
                        if self
                            .grants
                            .range(..end)
                            .next_back()
                            .is_some_and(|(_, &(other_end, _))| other_end > block.offset)
                        {
                            return Err(-9);
                        }
                        let result = self.send(data.to_vec(), false)?;
                        self.grants.insert(block.offset, (end, id));
                        return Ok(result);
                    }
                    if self.grants.get(&block.offset) != Some(&(end, id)) {
                        return Err(-9);
                    }
                    let result = self.send(data.to_vec(), true)?;
                    if RgfxComplete::read_from_bytes(&result)
                        .is_ok_and(|ev| ev.status == RGFX_STATUS_OK)
                    {
                        self.grants.remove(&block.offset);
                    }
                    return Ok(result);
                }
                false
            }
            RGFX_CMD_HEAP_TEXTURE_SIZE_AND_ALIGN | RGFX_CMD_ARGUMENT_LAYOUT => true,
            RGFX_CMD_QUEUE_CREATE..=RGFX_CMD_SHARED_TEXTURE_UNNAME => {
                let obj = u64::from_le_bytes(data.get(16..24).ok_or(-1)?.try_into().unwrap());
                if obj >> RGFX_CONTEXT_OBJ_ID_SHIFT != u64::from(id) {
                    return Err(-9);
                }
                match kind {
                    RGFX_CMD_LIBRARY_FROM_REGION => {
                        let chunk = RgfxLibraryFromRegion::read_from_bytes(data).map_err(|_| -1)?;
                        // Every chunk has an acknowledgement in BAR 2. Only
                        // the final chunk produces a completion on ring zero.
                        let last = chunk
                            .chunk_offset
                            .checked_add(chunk.byte_length)
                            .is_none_or(|end| end >= chunk.total_length);
                        return self.send(data.to_vec(), last);
                    }
                    RGFX_CMD_LIBRARY_LOOKUP | RGFX_CMD_PAGES_BUFFER_ADDRESS => {
                        return self.send(data.to_vec(), true);
                    }
                    RGFX_CMD_OBJECT_DESTROY
                    | RGFX_CMD_EVENT_CREATE
                    | RGFX_CMD_FENCE_CREATE
                    | RGFX_CMD_QUEUE_CREATE
                    | RGFX_CMD_HEAP_CREATE
                    | RGFX_CMD_HEAP_OVER_HOST_MEMORY
                    | RGFX_CMD_BUFFER_CREATE
                    | RGFX_CMD_BUFFER_OVER_HOST_MEMORY
                    | RGFX_CMD_BUFFER_AT_OFFSET
                    | RGFX_CMD_TEXTURE_CREATE
                    | RGFX_CMD_TEXTURE_FROM_BUFFER
                    | RGFX_CMD_TEXTURE_FROM_IOSURFACE
                    | RGFX_CMD_SAMPLER_CREATE
                    | RGFX_CMD_DEPTH_STENCIL_CREATE
                    | RGFX_CMD_LIBRARY_CREATE
                    | RGFX_CMD_COMPUTE_PIPELINE_CREATE
                    | RGFX_CMD_RENDER_PIPELINE_CREATE
                    | RGFX_CMD_SHARED_EVENT_CREATE
                    | RGFX_CMD_BUFFER_DID_MODIFY_RANGE
                    | RGFX_CMD_TEXTURE_VIEW
                    | RGFX_CMD_SHARED_EVENT_SET_VALUE
                    | RGFX_CMD_LINEAR_TEXTURE_FROM_BUFFER
                    | RGFX_CMD_MANAGED_BUFFER_CREATE
                    | RGFX_CMD_MANAGED_TEXTURE_CREATE
                    | RGFX_CMD_TEXTURE_REPLACE_REGION
                    | RGFX_CMD_TEXTURE_DID_MODIFY_DATA => {}
                    _ => return Err(-10),
                }
                matches!(
                    kind,
                    RGFX_CMD_QUEUE_CREATE
                        | RGFX_CMD_SAMPLER_CREATE
                        | RGFX_CMD_LIBRARY_CREATE
                        | RGFX_CMD_COMPUTE_PIPELINE_CREATE
                        | RGFX_CMD_RENDER_PIPELINE_CREATE
                )
            }
            _ => return Err(-10),
        };
        self.send(data.to_vec(), answered)
    }
    fn request(&mut self, op: u32, arg: u32, data: &[u8]) -> Result<Vec<u8>, i32> {
        match op {
            1 => Ok(self.read(RGFX_DEVICE_INFO_OFFSET, size_of::<RgfxDeviceInfo>())),
            2 => {
                // The accelerator kext hands out a 2 TiB slot per context.
                // Wire protocol has no OPEN: the first grant names the slot.
                let slot = self.contexts.trailing_ones();
                if slot == 32 {
                    return Err(-4);
                }
                self.contexts |= 1 << slot;
                Ok(words(&[
                    u64::from(slot + 1),
                    RGFX_CONTEXT_VA_BASE + u64::from(slot) * RGFX_CONTEXT_VA_SPAN,
                    RGFX_CONTEXT_VA_SPAN,
                ]))
            }
            3 | 4 if !(1..=32).contains(&arg) || self.contexts & (1 << (arg - 1)) == 0 => Err(-4),
            3 => {
                let close = RgfxContextClose {
                    header: RgfxMsgHeader {
                        r#type: RGFX_CMD_CONTEXT_CLOSE,
                        size: size_of::<RgfxContextClose>() as u32,
                        seqno: 0,
                    },
                    context: arg,
                    reserved_14: 0,
                };
                let answer = self.send(close.as_bytes().to_vec(), true)?;
                let done = RgfxComplete::read_from_bytes(&answer).map_err(|_| -8)?;
                if done.header.r#type != RGFX_EVT_COMPLETE || done.status != RGFX_STATUS_OK {
                    return Err(-11);
                }
                self.contexts &= !(1 << (arg - 1));
                self.grants.retain(|_, (_, owner)| *owner != arg);
                Ok(vec![])
            }
            4 => self.command(arg, data),
            5 => Ok(words(&[
                self.gpu.region_base() as u64,
                self.gpu.region_size(),
            ])),
            6 => Ok(words(&self.features.map(u64::from))),
            7 if arg != 0 => {
                self.gpu.mmio_write(RGFX_REG_DOORBELL.into(), arg);
                Ok(vec![])
            }
            _ => Err(-1),
        }
    }
}

/// # Safety
/// Input and output are disjoint, nonnull and accessible for the declared
/// lengths. Only the host adapter may dereference the process-local BAR.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn wsm_reims_control_v1(
    op: u32,
    arg: u32,
    input: *const u8,
    len: usize,
    output: *mut u8,
    capacity: usize,
) -> i32 {
    if input.is_null() || output.is_null() || len > DATA as usize {
        return -1;
    }
    std::panic::catch_unwind(|| -> Result<i32, i32> {
        let mut guard = RGFX.lock().map_err(|_| -12)?;
        if guard.is_none() {
            *guard = Some(Accelerator::new()?)
        }
        // SAFETY: caller guarantees both buffers and their valid lengths.
        let request = unsafe { std::slice::from_raw_parts(input, len) };
        let result = guard.as_mut().unwrap().request(op, arg, request)?;
        if result.len() > capacity {
            return Err(-13);
        }
        unsafe { std::ptr::copy_nonoverlapping(result.as_ptr(), output, result.len()) };
        Ok(result.len() as i32)
    })
    .unwrap_or(Err(-12))
    .unwrap_or_else(|code| code)
}
