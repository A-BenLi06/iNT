//! IOSurface client state shared by every mapping of the same surface.
use super::{BAD, Local, NOT_FOUND, UNSUPPORTED, codec::Reader};
use crate::vm::{GUEST_PAGE_SIZE, VmSpace};
use plist::{Dictionary, Value};
use std::collections::BTreeMap;
use std::sync::atomic::{AtomicU32, Ordering};

const BULK: u64 = 0x34;
const BULK_BYTES: usize = 0x84;
const TIMESTAMPS: u64 = 0x2000;
// WSM keeps its private bookkeeping after the five framework timestamps.
// No host pointers or unbounded lengths are stored in this guest-writable page.
const PURGEABLE: u64 = 0x2100;
const LOCK: usize = 0x2104;
const VALUES: u64 = 0x2110;
const MAX_VALUES: usize = (GUEST_PAGE_SIZE - VALUES) as usize;
const BUSY: u32 = 0xe00002d5;
const NO_SPACE: u32 = 0xe00002db;

// The feature mask is not ordered by address. For example bit 5 and
// IOSurfaceClientSetYCbCrMatrix both modify the same byte at state+0x6e.
const FIELDS: [(usize, usize); 22] = [
    (0, 32),
    (32, 16),
    (48, 8),
    (56, 1),
    (57, 1),
    (58, 1),
    (59, 1),
    (60, 1),
    (61, 1),
    (62, 1),
    (63, 1),
    (64, 24),
    (88, 4),
    (92, 8),
    (100, 1),
    (104, 8),
    (112, 4),
    (101, 1),
    (102, 1),
    (116, 12),
    (128, 2),
    (130, 2),
];

fn with_state<T>(
    vm: &mut VmSpace,
    state: u64,
    op: impl FnOnce(&mut VmSpace) -> Result<T, u32>,
) -> Result<T, u32> {
    let page = vm
        .shared_mapping(state, GUEST_PAGE_SIZE as usize)
        .ok_or(BAD)?;
    // SAFETY: the mapping is retained through the call, and the lock word is
    // naturally aligned within it. Never spin on a guest-controlled lock.
    let lock = unsafe { AtomicU32::from_ptr(page.page_ptr(0).add(LOCK).cast()) };
    lock.compare_exchange(0, 1, Ordering::Acquire, Ordering::Relaxed)
        .map_err(|_| BUSY)?;
    let result = op(vm);
    lock.store(0, Ordering::Release);
    result
}

fn bulk(vm: &mut VmSpace, state: u64, src: &[u8], mask: u64) -> Result<(), u32> {
    if src.len() > BULK_BYTES {
        return Err(BAD);
    }
    with_state(vm, state, |vm| {
        for (bit, (off, len)) in FIELDS.into_iter().enumerate() {
            if mask & (1 << bit) != 0
                && off + len <= src.len()
                && !vm.guest_write_bytes(state + BULK + off as u64, &src[off..off + len])
            {
                return Err(BAD);
            }
        }
        Ok(())
    })
}

pub(super) fn remove_bulk(vm: &mut VmSpace, state: u64, mask: u64) -> Result<(), u32> {
    bulk(vm, state, &[0; BULK_BYTES], mask)
}

pub(super) fn method(
    vm: &mut VmSpace,
    surfaces: &BTreeMap<u32, Local>,
    selector: u32,
    input: &[u64],
    data: &[u8],
    values: &mut [u64],
    cap: usize,
) -> Result<Vec<u8>, u32> {
    let state_for = |id: u64| {
        surfaces
            .get(&u32::try_from(id).map_err(|_| BAD)?)
            .map(|l| l.state)
            .ok_or(NOT_FOUND)
    };
    match (selector, input, values) {
        // IOSurfaceClientSetIndexedTimestamp. The framework's fast path
        // writes these exact five slots in its second shared block.
        (33, [id, index, stamp], []) if data.is_empty() && cap == 0 && *index < 5 => {
            let state = state_for(*id)?;
            with_state(vm, state, |vm| {
                vm.write_u64(state + TIMESTAMPS + index * 8, *stamp)
                    .then_some(())
                    .ok_or(BAD)
            })?;
        }
        (5, [id, matrix], []) if data.is_empty() && cap == 0 => {
            let state = state_for(*id)?;
            let byte = u8::try_from(*matrix).map_err(|_| BAD)?;
            with_state(vm, state, |vm| {
                vm.guest_write_bytes(state + 0x6e, &[byte])
                    .then_some(())
                    .ok_or(BAD)
            })?;
        }
        (20, [id, mode], [old]) if data.is_empty() && cap == 0 && *mode <= 3 => {
            let state = state_for(*id)?;
            *old = with_state(vm, state, |vm| {
                let prev = vm.read_u32(state + PURGEABLE).ok_or(BAD)?;
                // NonVolatile, Volatile, Empty, KeepCurrent. There is no
                // spontaneous memory-pressure eviction in the guest.
                if *mode != 3 && !vm.write_u32(state + PURGEABLE, *mode as u32) {
                    return Err(BAD);
                }
                Ok(prev as u64)
            })?;
        }
        (27, [], []) if data.len() == 0xa0 && cap == 0 => {
            let mut r = Reader(&data[0x88..]);
            let have = r.u64()? as usize;
            let changed = r.u64()?;
            let state = state_for(r.u32()? as u64)?;
            bulk(vm, state, data.get(..have).ok_or(BAD)?, changed)?;
        }
        (9..=11, [], []) if data.len() >= 13 => {
            let state = state_for(Reader(data).u32()? as u64)?;
            return with_state(vm, state, |vm| {
                attachments(vm, state, selector, &data[12..], cap)
            });
        }
        (5 | 9..=11 | 20 | 27 | 33, _, _) => return Err(BAD),
        _ => return Err(UNSUPPORTED),
    }
    Ok(Vec::new())
}

fn decode(data: &[u8]) -> Result<Value, u32> {
    let mut r = Reader(data);
    if !matches!(r.u32()?, 0xd3 | 0xd4) {
        return Err(BAD);
    }
    let value = r.object(&mut Vec::new(), 0)?;
    if !r.0.is_empty() {
        return Err(BAD);
    }
    Ok(value)
}

// Emit standalone OSSerializeBinary objects so references in the input do
// not depend on the order or lifetime of other dictionary entries.
fn encode(value: &Value) -> Result<Vec<u8>, u32> {
    fn emit(v: &Value, last: bool, out: &mut Vec<u8>, remaining: &mut usize) -> Result<(), u32> {
        *remaining = remaining.checked_sub(1).ok_or(NO_SPACE)?;
        let end = if last { 0x80000000u32 } else { 0 };
        let tag = match v {
            Value::Dictionary(d) => 0x01000000 | d.len() as u32,
            Value::Array(a) => 0x02000000 | a.len() as u32,
            Value::Integer(_) => 0x04000040,
            Value::String(s) => 0x09000000 | s.len() as u32,
            Value::Data(d) => 0x0a000000 | d.len() as u32,
            Value::Boolean(b) => 0x0b000000 | u32::from(*b),
            _ => return Err(BAD),
        };
        out.extend((tag | end).to_le_bytes());
        match v {
            Value::Dictionary(d) => {
                for (i, (k, v)) in d.iter().enumerate() {
                    *remaining = remaining.checked_sub(1).ok_or(NO_SPACE)?;
                    out.extend((0x08000000u32 | (k.len() + 1) as u32).to_le_bytes());
                    out.extend(k.as_bytes());
                    out.push(0);
                    out.resize(out.len().next_multiple_of(4), 0);
                    emit(v, i + 1 == d.len(), out, remaining)?;
                }
            }
            Value::Array(a) => {
                for (i, item) in a.iter().enumerate() {
                    emit(item, i + 1 == a.len(), out, remaining)?;
                }
            }
            Value::Integer(n) => out.extend(n.as_unsigned().ok_or(BAD)?.to_le_bytes()),
            Value::String(s) => out.extend(s.as_bytes()),
            Value::Data(d) => out.extend(d),
            _ => {}
        }
        out.resize(out.len().next_multiple_of(4), 0);
        if out.len() > MAX_VALUES {
            return Err(NO_SPACE);
        }
        Ok(())
    }
    let mut bytes = 0xd3u32.to_le_bytes().to_vec();
    emit(value, true, &mut bytes, &mut 2048)?;
    Ok(bytes)
}

fn attachments(
    vm: &mut VmSpace,
    state: u64,
    selector: u32,
    arg: &[u8],
    cap: usize,
) -> Result<Vec<u8>, u32> {
    let size = vm.read_u32(state + 0x28).ok_or(BAD)? as usize;
    let seed = vm.read_u32(state + 0x20).ok_or(BAD)?;
    if size > MAX_VALUES || cap < 4 && selector != 10 {
        return Err(BAD);
    }
    let mut dict = if size == 0 {
        Dictionary::new()
    } else {
        let mut bytes = vec![0; size];
        if !vm.guest_read_bytes(state + VALUES, &mut bytes) {
            return Err(BAD);
        }
        decode(&bytes)?.into_dictionary().ok_or(BAD)?
    };
    if selector == 9 {
        let mut update = decode(arg)?;
        if let Value::Array(items) = &mut update {
            match items.len() {
                1 => update = items.pop().unwrap(),
                2 => {
                    let key = items.pop().unwrap().into_string().ok_or(BAD)?;
                    let value = items.pop().unwrap();
                    let mut d = Dictionary::new();
                    d.insert(key, value);
                    update = Value::Dictionary(d);
                }
                _ => return Err(BAD),
            }
        }
        for (k, v) in update.into_dictionary().ok_or(BAD)? {
            if k.is_empty() || k.contains('\0') {
                return Err(BAD);
            }
            dict.insert(k, v);
        }
    } else {
        let key = std::str::from_utf8(arg.split(|b| *b == 0).next().unwrap()).map_err(|_| BAD)?;
        if selector == 10 {
            let payload = if key.is_empty() {
                encode(&Value::Dictionary(dict))?
            } else if let Some(v) = dict.get(key) {
                encode(v)?
            } else {
                return Ok(Vec::new());
            };
            if 12 + payload.len() > cap {
                return Err(NO_SPACE);
            }
            let seed = if seed == 0 { 3 } else { seed };
            let mut bytes: Vec<_> = [seed, seed, 0]
                .into_iter()
                .flat_map(u32::to_le_bytes)
                .collect();
            bytes.extend(payload);
            return Ok(bytes);
        }
        if key.is_empty() {
            dict.clear()
        } else {
            dict.remove(key);
        }
    }
    let payload = if dict.is_empty() {
        Vec::new()
    } else {
        encode(&Value::Dictionary(dict))?
    };
    let next = (seed | 1).wrapping_add(2);
    if !vm.guest_write_bytes(state + VALUES, &payload)
        || !vm.write_u32(state + 0x28, payload.len() as u32)
        || !vm.write_u32(state + 0x20, next)
    {
        return Err(BAD);
    }
    Ok(next.to_le_bytes().to_vec())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::shared::SharedMapping;
    use std::sync::Arc;

    fn fixture() -> (VmSpace, BTreeMap<u32, Local>, u64) {
        let mut vm = VmSpace::new();
        let page = Arc::new(SharedMapping::create(GUEST_PAGE_SIZE as usize).unwrap());
        let state = vm.import_shared(page.clone()).unwrap();
        let alias = vm.import_shared(page).unwrap();
        let clients = BTreeMap::from([(
            17,
            Local {
                state,
                base: 0,
                refs: 1,
                size: GUEST_PAGE_SIZE,
            },
        )]);
        (vm, clients, alias)
    }

    #[test]
    fn indexed_timestamps_and_purge_state_are_shared() {
        let (mut vm, clients, alias) = fixture();
        let stamp = 0xfedcba9876543210;
        method(&mut vm, &clients, 33, &[17, 4, stamp], &[], &mut [], 0).unwrap();
        assert_eq!(vm.read_u64(alias + TIMESTAMPS + 32), Some(stamp));
        assert_eq!(
            method(&mut vm, &clients, 33, &[17, 5, 1], &[], &mut [], 0),
            Err(BAD)
        );
        assert_eq!(
            method(&mut vm, &clients, 33, &[18, 1, 1], &[], &mut [], 0),
            Err(NOT_FOUND)
        );
        assert_eq!(vm.read_u64(alias + TIMESTAMPS + 40), Some(0));
        let mut old = [u64::MAX];
        for (mode, prev) in [(1, 0), (3, 1), (0, 1)] {
            method(&mut vm, &clients, 20, &[17, mode], &[], &mut old, 0).unwrap();
            assert_eq!(old, [prev]);
        }
    }

    #[test]
    fn bulk_fields_obey_mask_length_and_remove_trap() {
        let (mut vm, clients, alias) = fixture();
        let mut data = [0x55; 0xa0];
        data[0x98..0x9c].copy_from_slice(&17u32.to_le_bytes());
        data[0x88..0x90].copy_from_slice(&129u64.to_le_bytes());
        data[0x90..0x98].copy_from_slice(&((1u64 << 5) | (1 << 17) | (1 << 20)).to_le_bytes());
        method(&mut vm, &clients, 27, &[], &data, &mut [], 0).unwrap();
        assert_eq!(vm.read_u32(alias + 0x6c), Some(0x00550000));
        assert_eq!(vm.read_u32(alias + BULK + 100), Some(0x5500));
        assert_eq!(vm.read_u32(alias + BULK + 128), Some(0));
        method(&mut vm, &clients, 5, &[17, 3], &[], &mut [], 0).unwrap();
        remove_bulk(&mut vm, clients[&17].state, 1 << 17).unwrap();
        assert_eq!(vm.read_u32(alias + 0x6c), Some(0x00030000));
        assert_eq!(vm.read_u32(alias + BULK + 100), Some(0));
        data[0x88] = 133;
        assert_eq!(
            method(&mut vm, &clients, 27, &[], &data, &mut [], 0),
            Err(BAD)
        );
        assert_eq!(vm.read_u32(alias + 0x6c), Some(0x00030000));
    }

    #[test]
    fn named_attachments_publish_seed_and_reject_malformed_updates() {
        let (mut vm, clients, alias) = fixture();
        let mut set: Vec<_> = [
            17u32, 0, 0, 0xd3, 0x82000002, 0x04000020, 42, 0, 0x89000001, 0x78,
        ]
        .into_iter()
        .flat_map(u32::to_le_bytes)
        .collect();
        assert_eq!(
            method(&mut vm, &clients, 9, &[], &set, &mut [], 4).unwrap(),
            3u32.to_le_bytes()
        );
        let mut name = vec![0u8; 14];
        name[0] = 17;
        name[12] = b'x';
        let result = method(&mut vm, &clients, 10, &[], &name, &mut [], 128).unwrap();
        assert_eq!(
            decode(&result[12..]).unwrap().as_unsigned_integer(),
            Some(42)
        );
        set.pop();
        assert_eq!(
            method(&mut vm, &clients, 9, &[], &set, &mut [], 4),
            Err(BAD)
        );
        assert_eq!(vm.read_u32(alias + 0x20), Some(3));
        assert_eq!(
            method(&mut vm, &clients, 11, &[], &name, &mut [], 4).unwrap(),
            5u32.to_le_bytes()
        );
        assert!(
            method(&mut vm, &clients, 10, &[], &name, &mut [], 128)
                .unwrap()
                .is_empty()
        );
        assert_eq!(vm.read_u32(alias + 0x28), Some(0));
    }
}
