//! ReimsGraphics RgfxUserClientABI map 1. Only explicitly granted BAR 2
//! blocks are visible in the guest, with the control ring owned by the DLL.
use super::{BAD, UNSUPPORTED};
use crate::ipc::Client;
use crate::vm::{PROT_READ, PROT_WRITE, VmSpace};
use std::{
    collections::BTreeMap,
    sync::{
        Arc,
        atomic::{AtomicU32, AtomicU64, Ordering},
    },
};
use wsm_vgpu::Reims;

const FIRST_BLOCK: u64 = 0x0840_0000;
const PAGE: u64 = 0x4000;
const NO_SPACE: u32 = 0xe00002bd;

fn error(e: String) -> u32 {
    eprintln!("[wsm] reims-vgpu: {e}");
    0xe00002bc
}

#[derive(Default)]
pub(super) struct Accelerator {
    gpu: Option<Reims>,
    context: Option<Window>,
    seq: u64,
    chunk: u32,
}

struct Window {
    connection: u32,
    id: u32,
    base: u64,
    len: usize,
    allocations: BTreeMap<u64, u64>,
    queues: BTreeMap<u64, Queue>,
    wake_count: u64,
    planes: BTreeMap<u64, PlaneBlock>,
}
struct Queue {
    submit: u64,
    complete: u64,
    blocks: [u64; 2],
    observed: u64,
    retired: u64,
    writers: BTreeMap<u32, u64>,
}
struct PlaneBlock {
    surface: u32,
    plane: u64,
    length: u64,
    requested: u64,
    serial: u64,
    refs: u64,
}

#[derive(Debug, Default, PartialEq, Eq)]
struct Writeback {
    bar_nonuniform: bool,
    shared_nonuniform: bool,
    mismatched_rows: u32,
}

impl PlaneBlock {
    // RgfxIOSurface.mm lays plane zero at the start of the copy block,
    // rounding the IOSurface stride up to kShadowRowAlign. Only compare
    // live pixels. A diagnostic read must not change the VM fault state.
    fn inspect(
        &self,
        vm: &VmSpace,
        bar: u64,
        shared: u64,
        plane: &crate::surface::Plane,
    ) -> Option<Writeback> {
        let stride = u64::from(plane.stride);
        let pitch = stride.next_multiple_of(256);
        let rows = u64::from(plane.height);
        let bytes = u64::from(plane.width) * 4;
        if plane.bytes_per_element != 4
            || !(4..=65536).contains(&bytes)
            || bytes > stride
            || rows > 16384
            || self.plane != u64::from(plane.offset)
            || stride * rows != self.length
            || pitch * rows > self.requested
        {
            return None;
        }
        let mut a = vec![0; bytes as usize];
        let mut b = vec![0; bytes as usize];
        let mut first = [[0u8; 3]; 2];
        let mut result = Writeback::default();
        for row in 0..rows {
            if !vm.read_bytes(bar + row * pitch, &mut a)
                || !vm.read_bytes(shared + self.plane + row * stride, &mut b)
            {
                return None;
            }
            if row == 0 {
                first[0].copy_from_slice(&a[..3]);
                first[1].copy_from_slice(&b[..3]);
            }
            result.bar_nonuniform |= a.chunks_exact(4).any(|p| p[..3] != first[0]);
            result.shared_nonuniform |= b.chunks_exact(4).any(|p| p[..3] != first[1]);
            result.mismatched_rows += u32::from(a != b);
        }
        Some(result)
    }
}

fn packet(cmd: u32, payload: &[u64]) -> Vec<u8> {
    let mut data = cmd.to_le_bytes().to_vec();
    data.extend((16 + payload.len() as u32 * 8).to_le_bytes());
    data.extend(0u64.to_le_bytes());
    data.extend(payload.iter().copied().flat_map(u64::to_le_bytes));
    data
}
fn completed(reply: &[u8]) -> Result<u32, u32> {
    if reply.len() != 24 || reply[..4] != 256u32.to_le_bytes() {
        return Err(BAD);
    }
    Ok(u32::from_le_bytes(reply[16..20].try_into().unwrap()))
}

impl Window {
    fn writing(&self, surface: u32) -> bool {
        self.queues
            .values()
            .any(|q| q.writers.contains_key(&surface))
    }
    fn retire(&mut self, ipc: &mut Client, obj: u64, seqno: u64) -> Result<(), u32> {
        let queue = self.queues.get_mut(&obj).ok_or(BAD)?;
        queue.retired = queue.retired.max(seqno);
        let mut done = Vec::new();
        queue.writers.retain(|&surface, last| {
            if *last <= seqno {
                done.push(surface);
                false
            } else {
                true
            }
        });
        for surface in done {
            if !self.writing(surface) {
                // Commit already advanced the seed. The bundle retires
                // after copying its pixels back to the shared section.
                let _ = ipc.unlock_surface_seed(surface, false);
            }
        }
        Ok(())
    }

    fn free_space(&self, size: u64, align: u64) -> Option<u64> {
        let mut start = FIRST_BLOCK.checked_next_multiple_of(align)?;
        for (&offset, &len) in &self.allocations {
            if start.checked_add(size)? <= offset {
                return Some(start);
            }
            start = (offset + len).checked_next_multiple_of(align)?;
        }
        (start.checked_add(size)? <= (self.len as u64).checked_sub(0x40000)?).then_some(start)
    }
    fn ring_block(&self, offset: u64, len: u64) -> Result<u64, u32> {
        if !len.is_power_of_two() || len > u32::MAX as u64 || offset % 8 != 0 {
            return Err(BAD);
        }
        let (&start, &size) = self.allocations.range(..=offset).next_back().ok_or(BAD)?;
        if offset
            .checked_add(len + 256)
            .is_none_or(|end| end > start + size)
        {
            return Err(BAD);
        }
        Ok(start)
    }
}
impl Drop for Accelerator {
    fn drop(&mut self) {
        if let (Some(gpu), Some(window)) = (&mut self.gpu, self.context.take()) {
            let _ = gpu.close_context(window.id);
        }
    }
}
impl Accelerator {
    pub(super) fn writing(&self, surface: u32) -> bool {
        self.context.as_ref().is_some_and(|w| w.writing(surface))
    }
    pub(super) fn release_writers(&mut self, ipc: &mut Client) {
        if let Some(w) = self.context.as_mut() {
            for obj in w.queues.keys().copied().collect::<Vec<_>>() {
                let _ = w.retire(ipc, obj, u64::MAX);
            }
        }
    }
    pub(super) fn wait_pending(&mut self, connection: u32, last: u64) -> bool {
        let Some(w) = self.context.as_mut().filter(|w| w.connection == connection) else {
            return false;
        };
        if w.wake_count != last {
            return false;
        }
        if w.queues.is_empty() {
            return true;
        }
        let Some((base, _)) = self.gpu.as_mut().and_then(|g| g.region().ok()) else {
            return false;
        };
        for queue in w.queues.values_mut() {
            // SAFETY: ring_block checked both aligned words and the whole
            // data ring. Free cannot unmap a live queue. BAR 2 is held by
            // the DLL and the producer publishes a record with release.
            let at = |delta: usize| unsafe {
                AtomicU64::from_ptr(base.add(queue.complete as usize + delta).cast())
                    .load(Ordering::Acquire)
            };
            let producer = at(0);
            if producer != queue.observed {
                queue.observed = producer;
                if producer != at(64) {
                    w.wake_count = w.wake_count.wrapping_add(1);
                    return false;
                }
            }
        }
        true
    }

    pub(super) fn close(&mut self, vm: &mut VmSpace, ipc: &mut Client, connection: u32) {
        if self
            .context
            .as_ref()
            .is_some_and(|w| w.connection == connection)
        {
            self.release_writers(ipc);
            let window = self.context.take().unwrap();
            vm.unmap(window.base, window.len as u64);
            if let Some(gpu) = self.gpu.as_mut() {
                let _ = gpu.close_context(window.id).map_err(error);
            }
            self.chunk = 0;
        }
    }

    pub(super) fn method(
        &mut self,
        vm: &mut VmSpace,
        ipc: &mut Client,
        surfaces: &BTreeMap<u32, super::Local>,
        conn: u32,
        selector: u32,
        input: &[u64],
        data: &[u8],
        values: &mut [u64],
        cap: usize,
    ) -> Result<Vec<u8>, u32> {
        if self.gpu.is_none() {
            self.gpu = Reims::from_env().map_err(error)?;
        }
        let gpu = self.gpu.as_mut().ok_or(UNSUPPORTED)?;
        let n = values.len();
        if !matches!(selector, 0x105 | 0x10c) && !data.is_empty() {
            return Err(BAD);
        }
        match (selector, input, n) {
            (3, [], 3) => {
                let flags = gpu.features().map_err(error)?;
                // ContextSpan is the only optional kext extension enabled.
                values.copy_from_slice(&[u64::from(flags[0] & 4), 1 << 5, 1]);
                return Ok(vec![]);
            }
            (0x10b, [], 0) => {
                let mut info = gpu.device_info().map_err(error)?;
                // An absent video driver has a zero-version RgfxVideoCaps.
                if cap == info.len() + 1552 {
                    info.resize(cap, 0)
                }
                if cap != info.len() {
                    return Err(BAD);
                }
                return Ok(info);
            }
            (0x100, [], 5 | 6) if self.context.is_none() => {
                let (_, len) = gpu.region().map_err(error)?;
                let base = vm
                    .map_anon_aligned(0, len as u64, 0, 0, PROT_READ | PROT_WRITE, false)
                    .map_err(|_| NO_SPACE)?;
                let ctx = gpu.open_context().map_err(|e| {
                    vm.unmap(base, len as u64);
                    error(e)
                })?;
                let id = ctx.id;
                values.copy_from_slice(
                    &[
                        id as u64,
                        (id as u64) << 40,
                        ctx.va_base,
                        base,
                        len as u64,
                        ctx.va_span,
                    ][..n],
                );
                self.context = Some(Window {
                    connection: conn,
                    id,
                    base,
                    len,
                    allocations: Default::default(),
                    queues: Default::default(),
                    wake_count: 0,
                    planes: Default::default(),
                });
                eprintln!("[wsm] reims-vgpu opened RGFX context={id} region={len}");
                return Ok(vec![]);
            }
            _ => {}
        }
        let w = self
            .context
            .as_mut()
            .filter(|w| w.connection == conn)
            .ok_or(BAD)?;
        let id = u64::from(w.id);
        let mut send = |mut msg: Vec<u8>| {
            self.seq = self.seq.checked_add(1).ok_or(NO_SPACE)?;
            let len = msg.len() as u32;
            msg[4..8].copy_from_slice(&len.to_le_bytes());
            msg[8..16].copy_from_slice(&self.seq.to_le_bytes());
            gpu.control(w.id, &msg).map_err(error)
        };
        match (selector, input, n) {
            (0x107, &[last], 1) if last != w.wake_count => values[0] = w.wake_count,
            (0x10c, [], 0) if data.len() >= 24 && (data.len() - 24).is_multiple_of(16) => {
                let word = |at: usize| u64::from_le_bytes(data[at..at + 8].try_into().unwrap());
                let (obj, seqno, count) = (word(0), word(8), word(16));
                if count > 1024 || count != (data.len() - 24) as u64 / 16 || seqno == 0 {
                    return Err(BAD);
                }
                if seqno <= w.queues.get(&obj).ok_or(BAD)?.retired {
                    return Ok(vec![]);
                }
                for at in (24..data.len()).step_by(16) {
                    let Some(block) = w.planes.get(&word(at)) else {
                        continue;
                    };
                    let surface = block.surface;
                    let Some(local) = surfaces.get(&surface) else {
                        continue;
                    };
                    if u64::from(surface) != word(at + 8) {
                        continue;
                    }
                    let Some(state) = vm.shared_mapping(local.state, PAGE as usize) else {
                        continue;
                    };
                    // One producer lock per surface across all this task's
                    // queues. The last queue to retire releases it.
                    if !w.writing(surface) && ipc.lock_surface(surface, 0).is_err() {
                        continue;
                    }
                    let last = w
                        .queues
                        .get_mut(&obj)
                        .unwrap()
                        .writers
                        .entry(surface)
                        .or_default();
                    if *last < seqno {
                        *last = seqno;
                        // RgfxIOSurfaceWritesPosted snapshots IOSurfaceGetSeed
                        // immediately after this method. Other holders must
                        // see the new generation before our write retires.
                        // SAFETY: the retained state page contains the same
                        // aligned word used by sessiond's Entry::seed().
                        let seed = unsafe { AtomicU32::from_ptr(state.page_ptr(0).add(12).cast()) };
                        seed.fetch_add(1, Ordering::AcqRel);
                    }
                }
            }
            (9, &[obj, seqno], 0) => {
                if std::env::var_os("WSM_TRACE_RGFX_PIXELS").is_some() {
                    let queue = w.queues.get(&obj).ok_or(BAD)?;
                    eprintln!(
                        "[wsm] RGFX retire queue={obj:#x} seq={seqno} writers={:?}",
                        queue.writers
                    );
                    for (&offset, block) in &w.planes {
                        let id = block.surface;
                        if queue.writers.get(&id).is_none_or(|&seq| seq > seqno) {
                            continue;
                        }
                        if let Some(local) = surfaces.get(&id)
                            && let Ok(view) = ipc.lookup_surface(id)
                        {
                            let _ = ipc.release_surface(id);
                            let pixels =
                                view.desc.planes.first().and_then(|p| {
                                    block.inspect(vm, w.base + offset, local.base, p)
                                });
                            eprintln!("[wsm] RGFX writeback surface={id} pixels={pixels:?}");
                        }
                    }
                }
                w.retire(ipc, obj, seqno)?;
            }
            (0x101, &[bytes, align], 1) | (0x109, &[_, align, bytes], 4) if bytes > 0 => {
                let mut plane = None;
                let align = if selector == 0x109 {
                    // The guest bundle copies IOSurface planes into this
                    // process's BAR and handles upload/download itself.
                    // Direct physical-page import is not advertised.
                    let addr = input[0];
                    let length = input[1];
                    if length == 0 || length > bytes || !bytes.is_multiple_of(4096) {
                        return Err(BAD);
                    }
                    let (&surface, local) = surfaces
                        .iter()
                        .find(|(_, s)| {
                            addr >= s.base
                                && addr
                                    .checked_add(length)
                                    .is_some_and(|e| e <= s.base + s.size)
                        })
                        .ok_or(BAD)?;
                    let delta = addr - local.base;
                    if let Some((&offset, block)) = w
                        .planes
                        .iter_mut()
                        .find(|(_, b)| b.surface == surface && b.plane == delta)
                    {
                        if block.requested != bytes || block.length != length {
                            return Err(BAD);
                        }
                        block.refs = block.refs.checked_add(1).ok_or(NO_SPACE)?;
                        values.copy_from_slice(&[offset, bytes, block.serial, 0]);
                        return Ok(vec![]);
                    }
                    plane = Some((surface, delta, length));
                    PAGE
                } else {
                    align
                };
                if !align.is_power_of_two() {
                    return Err(BAD);
                }
                let size = bytes.checked_next_multiple_of(PAGE).ok_or(BAD)?;
                let offset = w.free_space(size, align.max(PAGE)).ok_or(NO_SPACE)?;
                send(packet(
                    if plane.is_some() { 756 } else { 755 },
                    &[id, offset, size],
                ))?;
                let (ptr, len) = gpu.region().map_err(error)?;
                // The DLL owns the BAR for the process lifetime. The context
                // grants only page-aligned, disjoint allocations. Reims ring
                // producer/consumer indices synchronize command access.
                let map = unsafe {
                    vm.map_device_fixed(Arc::new(w.id), ptr, len, w.base + offset, size, offset)
                };
                if map.is_err() {
                    let _ = gpu.control(w.id, &packet(754, &[id, offset, size]));
                    return Err(NO_SPACE);
                }
                w.allocations.insert(offset, size);
                if let Some((surface, plane, length)) = plane {
                    w.planes.insert(
                        offset,
                        PlaneBlock {
                            surface,
                            plane,
                            length,
                            requested: bytes,
                            serial: self.seq,
                            refs: 1,
                        },
                    );
                    values.copy_from_slice(&[offset, bytes, self.seq, 1]);
                } else {
                    values[0] = offset;
                }
            }
            (0x102 | 8, &[offset], 0) => {
                let &size = w.allocations.get(&offset).ok_or(BAD)?;
                if (selector == 8) != w.planes.contains_key(&offset) {
                    return Err(BAD);
                }
                if let Some(block) = w.planes.get_mut(&offset)
                    && block.refs > 1
                {
                    block.refs -= 1;
                    return Ok(vec![]);
                }
                if w.queues.values().any(|q| q.blocks.contains(&offset)) {
                    return Err(BAD);
                }
                if completed(&send(packet(754, &[id, offset, size]))?)? != 0 {
                    return Err(BAD);
                }
                vm.map_anon_fixed(w.base + offset, size, 0, PROT_READ | PROT_WRITE)
                    .map_err(|_| NO_SPACE)?;
                w.allocations.remove(&offset);
                w.planes.remove(&offset);
            }
            (0x103, &[obj, sub, done, slen, dlen, prio], 1)
                if obj >> 40 == id && !w.queues.contains_key(&obj) =>
            {
                let a = w.ring_block(sub, slen)?;
                let b = w.ring_block(done, dlen)?;
                if sub < done + dlen + 256 && done < sub + slen + 256
                    || w.planes.contains_key(&a)
                    || w.planes.contains_key(&b)
                {
                    return Err(BAD);
                }
                let status = completed(&send(packet(
                    512,
                    &[obj, sub, done, slen | (dlen << 32), prio & 0xffffffff],
                ))?)?;
                if status == 0 {
                    w.queues.insert(
                        obj,
                        Queue {
                            submit: sub,
                            complete: done,
                            blocks: [a, b],
                            observed: 0,
                            retired: 0,
                            writers: BTreeMap::new(),
                        },
                    );
                }
                values[0] = status.into();
            }
            (0x104, &[obj], 0) if w.queues.contains_key(&obj) => {
                send(packet(513, &[obj]))?;
                w.retire(ipc, obj, u64::MAX)?;
                w.queues.remove(&obj);
            }
            (0x105, [], 1) if data.len() >= 24 && data.len().is_multiple_of(8) => {
                let cmd = u32::from_le_bytes(data[..4].try_into().unwrap());
                if !(513..=575).contains(&cmd) {
                    return Err(UNSUPPORTED);
                }
                let result = send(data.to_vec())?;
                if cmd == 513 {
                    let obj = u64::from_le_bytes(data[16..24].try_into().unwrap());
                    if w.queues.contains_key(&obj) {
                        w.retire(ipc, obj, u64::MAX)?;
                        w.queues.remove(&obj);
                    }
                }
                values[0] = self.seq;
                return Ok(result);
            }
            (0x106, [], 1 | 2) if self.chunk < 255 => {
                send(packet(753, &[id | ((self.chunk as u64) << 32)]))?;
                values[0] = 1 + self.chunk as u64 * 64;
                if n == 2 {
                    values[1] = 64;
                }
                self.chunk += 1;
            }
            (0, &[ring], 0) if w.queues.values().any(|q| q.submit == ring) => {
                gpu.doorbell(ring as u32).map_err(error)?
            }
            _ => return Err(UNSUPPORTED),
        }
        Ok(vec![])
    }
}

#[cfg(test)]
mod tests {
    use super::super::Local;
    use super::*;
    use crate::surface::SurfaceDesc;

    #[test]
    #[ignore = "requires WSM_REIMS_DLL and Vulkan"]
    fn surface_refs_completions_and_write_retirement() {
        let mut acc = Accelerator::default();
        let mut vm = VmSpace::new();
        let mut ipc = Client::default();
        // 252 byte rows in the shared section, 256 in the GPU shadow.
        let surface = ipc.create_surface(SurfaceDesc::bgra(63, 64)).unwrap();
        let id = surface.id;
        let addr = vm.import_shared(surface.mapping).unwrap();
        let state = vm.import_shared(surface.state).unwrap();
        let surfaces = BTreeMap::from([(
            id,
            Local {
                base: addr,
                size: PAGE,
                refs: 1,
                state,
            },
        )]);
        macro_rules! call {
            ($method:expr,$args:expr,$data:expr,$count:literal) => {{
                let mut out = [0u64; $count];
                acc.method(
                    &mut vm, &mut ipc, &surfaces, 1, $method, $args, $data, &mut out, 0,
                )
                .unwrap();
                out
            }};
        }
        let ctx = call!(0x100, &[], &[], 6);
        assert!(acc.wait_pending(1, 0));
        let args = [addr, 252 * 64, 0x5000];
        let plane = call!(0x109, &args, &[], 4);
        assert_eq!(plane[3], 1);
        assert_eq!(
            call!(0x109, &args, &[], 4),
            [plane[0], args[2], plane[2], 0]
        );
        call!(8, &[plane[0]], &[], 0);
        let obj = ctx[1] + 1;
        let [sub] = call!(0x101, &[0x40000, PAGE], &[], 1);
        let done = sub + 0x20000;
        assert_eq!(
            call!(0x103, &[obj, sub, done, 0x8000, 0x8000, 0], &[], 1),
            [0]
        );
        assert!(acc.wait_pending(1, 0));
        // Render directly into a TEXTURE_FROM_IOSURFACE over BLOCK_SHARE.
        let [resource] = call!(0x106, &[], &[], 1);
        let (buffer, texture, source) = (obj + 2, obj + 3, obj + 4);
        let [staging] = call!(0x101, &[PAGE, PAGE], &[], 1);
        call!(
            0x105,
            &[],
            &packet(0x205, &[buffer, ctx[2], plane[0], args[2], 0]),
            1
        );
        call!(
            0x105,
            &[],
            &packet(0x205, &[source, ctx[2] + 0x10000, staging, PAGE, 0]),
            1
        );
        let pair = |a: u64, b: u64| a | (b << 32);
        let tex = packet(
            0x209,
            &[
                texture,
                resource,
                buffer,
                0,
                256,
                id.into(),
                pair(80, 2),
                pair(63, 64),
                pair(1, 1),
                pair(1, 1),
                5,
                0,
                u64::MAX,
            ],
        );
        call!(0x105, &[], &tex, 1);
        // One render pass clearing to opaque red, followed by a blit
        // replacing a single row with green. No CPU write to the target.
        let mut ops = vec![0u64; 31];
        ops[0] = pair(1, 248);
        ops[1] = 1;
        ops[20] = texture;
        ops[22] = 1f64.to_bits();
        ops[25] = 1f64.to_bits();
        ops[26] = pair(2, 1); // MTLLoadActionClear, MTLStoreActionStore.
        let end = pair(4, 8);
        ops.extend([
            end,
            pair(3, 8),
            pair(0x3001, 112),
            source,
            texture,
            0,
            256,
            256,
            63,
            1,
            1,
            0,
            0,
            0,
            31,
            0,
            end,
        ]);
        assert!(vm.guest_write_bytes(ctx[3] + staging, &[0, 255, 0, 255].repeat(63)));
        let mut payload = vec![obj, obj + 1, ops.len() as u64 * 8];
        payload.extend(ops);
        let mut cb = packet(0x300, &payload);
        cb[8..16].copy_from_slice(&1u64.to_le_bytes());
        assert!(vm.guest_write_bytes(ctx[3] + sub + 256, &cb));
        let (base, _) = acc.gpu.as_mut().unwrap().region().unwrap();
        // SAFETY: aligned producer word of this test's granted ring.
        unsafe {
            AtomicU64::from_ptr(base.add(sub as usize).cast())
                .store(cb.len() as u64, Ordering::SeqCst)
        };
        call!(0, &[sub], &[], 0);
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
        while acc.wait_pending(1, 0) {
            assert!(std::time::Instant::now() < deadline);
            std::thread::yield_now();
        }
        assert_eq!(call!(0x107, &[0], &[], 1), [1]);
        let write = |seq| {
            [obj, seq, 1, plane[0], u64::from(id)]
                .into_iter()
                .flat_map(u64::to_le_bytes)
                .collect::<Vec<_>>()
        };
        assert_eq!(vm.read_u32(state + 12), Some(1));
        call!(0x10c, &[], &write(1), 0);
        assert_eq!(vm.read_u32(state + 12), Some(2));
        call!(0x10c, &[], &write(1), 0);
        assert_eq!(vm.read_u32(state + 12), Some(2));
        // A scheduled event can wake the client before actual completion.
        let mut taken = 0;
        loop {
            assert!(std::time::Instant::now() < deadline);
            // SAFETY: the aligned producer and consumer of this live,
            // exclusively owned queue. The single submission cannot wrap.
            let complete = unsafe { base.add(done as usize) };
            let produced = unsafe { AtomicU64::from_ptr(complete.cast()).load(Ordering::Acquire) };
            if produced == taken {
                std::thread::yield_now();
                continue;
            }
            let at = ctx[3] + done + 256 + taken;
            let size = u64::from(vm.read_u32(at + 4).unwrap());
            assert!((16..=produced - taken).contains(&size));
            let finished = vm.read_u32(at) == Some(0x400);
            if finished {
                assert!(size >= 48);
                assert_eq!(vm.read_u64(at + 16), Some(obj + 1));
                assert_eq!(vm.read_u32(at + 40), Some(0));
            }
            taken += size;
            unsafe { AtomicU64::from_ptr(complete.add(64).cast()).store(taken, Ordering::Release) };
            if finished {
                break;
            }
        }
        // Emulate the guest bundle's row copy at completion, before retire.
        let mut expected = Vec::new();
        for y in 0..64 {
            let mut row = [0; 252];
            assert!(vm.guest_read_bytes(ctx[3] + plane[0] + y * 256, &mut row));
            let pixel = if y == 31 {
                [0, 255, 0, 255]
            } else {
                [0, 0, 255, 255]
            };
            assert!(
                row.chunks_exact(4).all(|p| p == pixel),
                "row {y} starts with {:?}",
                &row[..4]
            );
            expected.extend(row);
            assert!(vm.guest_write_bytes(addr + y * 252, &row));
        }
        let view = ipc.lookup_surface(id).unwrap();
        let other = vm.import_shared(view.mapping).unwrap();
        assert_ne!(addr, other);
        let block = &acc.context.as_ref().unwrap().planes[&plane[0]];
        assert_eq!(
            block.inspect(&vm, ctx[3] + plane[0], other, &view.desc.planes[0]),
            Some(Writeback {
                bar_nonuniform: true,
                shared_nonuniform: true,
                mismatched_rows: 0
            })
        );
        call!(0x10c, &[], &write(2), 0);
        assert_eq!(vm.read_u32(state + 12), Some(3));
        call!(9, &[obj, 1], &[], 0);
        assert!(acc.writing(id));
        assert!(ipc.lock_surface(id, 0).is_err());
        call!(9, &[obj, 2], &[], 0);
        assert!(!acc.writing(id));
        assert_eq!(ipc.lock_surface_seed(id, 0).unwrap(), 3);
        let serial = ipc.swap_surface(id).unwrap();
        // Committed bytes must survive an accidental write through an old
        // guest alias. This uses the real display IPC snapshot and lease.
        assert!(vm.guest_write_bytes(other, &[0; 4]));
        let frame = ipc.acquire_frame(0).unwrap().unwrap();
        assert_eq!((frame.id, frame.serial), (id, serial));
        let mut pixels = vec![0; frame.len()];
        let mut rendered = vec![0; expected.len()];
        frame.copy_pixels(&mut pixels).unwrap();
        acc.gpu
            .as_mut()
            .unwrap()
            .blit(63, 64, 252, &pixels, &mut rendered)
            .unwrap();
        assert_eq!(rendered, expected);
        drop(frame);
        ipc.release_surface(id).unwrap();
        call!(0x10c, &[], &write(3), 0);
        for handle in [texture, buffer, source] {
            call!(0x105, &[], &packet(0x201, &[handle]), 1);
        }
        call!(8, &[plane[0]], &[], 0);
        assert!(!vm.guest_read_bytes(ctx[3] + plane[0], &mut [0; 4]));
        acc.close(&mut vm, &mut ipc, 1);
        ipc.lock_surface(id, 0).unwrap();
        ipc.unlock_surface(id).unwrap();
    }
}
