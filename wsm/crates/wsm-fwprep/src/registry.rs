use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::Write;
use std::path::Path;

use serde::{Deserialize, Serialize};

use crate::codec::lzfse::decompress_lzfse;
use crate::error::{FwprepError, Result};

pub const REGISTRY_MAGIC: &[u8; 8] = b"WSMREG01";
pub const REGISTRY_VERSION: u32 = 1;

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct DeviceTreeNode {
    pub name: String,
    pub properties: BTreeMap<String, Vec<u8>>,
    pub children: Vec<DeviceTreeNode>,
}

impl DeviceTreeNode {
    pub fn new(name: impl Into<String>) -> Self {
        let name = name.into();
        let mut properties = BTreeMap::new();
        let mut name_bytes = name.as_bytes().to_vec();
        name_bytes.push(0);
        properties.insert("name".to_string(), name_bytes);
        Self {
            name,
            properties,
            children: Vec::new(),
        }
    }

    pub fn set_prop_str(&mut self, key: impl Into<String>, value: &str) {
        let mut v = value.as_bytes().to_vec();
        v.push(0);
        self.properties.insert(key.into(), v);
    }

    pub fn set_prop_u32(&mut self, key: impl Into<String>, value: u32) {
        self.properties
            .insert(key.into(), value.to_le_bytes().to_vec());
    }

    pub fn set_prop_bytes(&mut self, key: impl Into<String>, value: Vec<u8>) {
        self.properties.insert(key.into(), value);
    }

    pub fn find_by_name(&self, target: &str) -> Option<&DeviceTreeNode> {
        if self.name == target {
            return Some(self);
        }
        for c in &self.children {
            if let Some(found) = c.find_by_name(target) {
                return Some(found);
            }
        }
        None
    }

    pub fn find_by_name_mut(&mut self, target: &str) -> Option<&mut DeviceTreeNode> {
        if self.name == target {
            return Some(self);
        }
        for c in &mut self.children {
            if let Some(found) = c.find_by_name_mut(target) {
                return Some(found);
            }
        }
        None
    }

    pub fn node_count(&self) -> usize {
        1 + self.children.iter().map(Self::node_count).sum::<usize>()
    }
}

/// Extract the payload OCTET STRING from an ASN.1 DER `IM4P` file, decompressing LZFSE if needed.
///
/// IM4P structure:
/// ```text
/// SEQUENCE {
///   IA5String "IM4P"
///   IA5String type (e.g. "dtre")
///   IA5String description
///   OCTET STRING payload (raw Apple DeviceTree or LZFSE bvx2/bvx-/bvxn compressed)
///   ...
/// }
/// ```
pub fn extract_im4p_payload(der: &[u8]) -> Result<(String, Vec<u8>)> {
    let (payload_type, payload_bytes) = raw_im4p_payload(der)?;
    let decoded = if payload_bytes.len() >= 4
        && matches!(&payload_bytes[0..4], b"bvx1" | b"bvx2" | b"bvx-" | b"bvxn")
    {
        decompress_lzfse(payload_bytes)?
    } else {
        payload_bytes.to_vec()
    };
    Ok((payload_type, decoded))
}

pub(crate) fn raw_im4p_payload(der: &[u8]) -> Result<(String, &[u8])> {
    let (tag, body, end) = read_der_tlv(der, 0)?;
    if tag != 0x30 || end != der.len() {
        return Err(FwprepError::invalid(
            "im4p",
            "expected a single outer ASN.1 SEQUENCE (0x30)",
        ));
    }

    let (t0, magic_bytes, next) = read_der_tlv(body, 0)?;
    if t0 != 0x16 || magic_bytes != b"IM4P" {
        return Err(FwprepError::invalid("im4p", "missing IM4P IA5String tag"));
    }

    let (t1, type_bytes, next) = read_der_tlv(body, next)?;
    if t1 != 0x16 {
        return Err(FwprepError::invalid("im4p", "missing IM4P type IA5String"));
    }
    let payload_type = String::from_utf8_lossy(type_bytes).to_string();

    let (t2, _desc_bytes, next) = read_der_tlv(body, next)?;
    if t2 != 0x16 {
        return Err(FwprepError::invalid(
            "im4p",
            "missing IM4P description IA5String",
        ));
    }
    let (t3, payload_bytes, _) = read_der_tlv(body, next)?;
    if t3 != 0x04 {
        return Err(FwprepError::invalid(
            "im4p",
            "IM4P payload is not OCTET STRING (0x04)",
        ));
    }

    Ok((payload_type, payload_bytes))
}

/// Wrap raw or LZFSE-compressed DeviceTree bytes into a valid ASN.1 DER `IM4P` container (for tests/fixtures).
pub fn build_im4p_der(payload_type: &str, description: &str, payload: &[u8]) -> Vec<u8> {
    let mut inner = Vec::new();
    write_der_tlv(&mut inner, 0x16, b"IM4P");
    write_der_tlv(&mut inner, 0x16, payload_type.as_bytes());
    write_der_tlv(&mut inner, 0x16, description.as_bytes());
    write_der_tlv(&mut inner, 0x04, payload);
    let mut outer = Vec::new();
    write_der_tlv(&mut outer, 0x30, &inner);
    outer
}

fn read_der_tlv(data: &[u8], offset: usize) -> Result<(u8, &[u8], usize)> {
    if offset + 2 > data.len() {
        return Err(FwprepError::invalid("im4p", "truncated DER TLV header"));
    }
    let tag = data[offset];
    let len_byte = data[offset + 1];
    let (len, val_start) = if (len_byte & 0x80) == 0 {
        (len_byte as usize, offset + 2)
    } else {
        let num_bytes = (len_byte & 0x7F) as usize;
        if num_bytes == 0 || num_bytes > 4 || offset + 2 + num_bytes > data.len() {
            return Err(FwprepError::invalid("im4p", "invalid DER length encoding"));
        }
        let mut l = 0usize;
        for i in 0..num_bytes {
            l = (l << 8) | (data[offset + 2 + i] as usize);
        }
        (l, offset + 2 + num_bytes)
    };
    let val_end = val_start + len;
    if val_end > data.len() {
        return Err(FwprepError::invalid("im4p", "DER TLV value exceeds buffer"));
    }
    Ok((tag, &data[val_start..val_end], val_end))
}

fn write_der_tlv(out: &mut Vec<u8>, tag: u8, val: &[u8]) {
    out.push(tag);
    let len = val.len();
    if len < 0x80 {
        out.push(len as u8);
    } else if len <= 0xFF {
        out.push(0x81);
        out.push(len as u8);
    } else if len <= 0xFFFF {
        out.push(0x82);
        out.extend_from_slice(&(len as u16).to_be_bytes());
    } else {
        out.push(0x84);
        out.extend_from_slice(&(len as u32).to_be_bytes());
    }
    out.extend_from_slice(val);
}

/// Parse Apple's flat binary DeviceTree (`DeviceTreeNode` + `DeviceTreeNodeProperty` with 4-byte alignment).
pub fn parse_apple_devicetree(data: &[u8]) -> Result<DeviceTreeNode> {
    let mut pos = 0usize;
    parse_dt_node(data, &mut pos)
}

fn parse_dt_node(data: &[u8], pos: &mut usize) -> Result<DeviceTreeNode> {
    if *pos + 8 > data.len() {
        return Err(FwprepError::invalid("devicetree", "truncated node header"));
    }
    let n_props = u32::from_le_bytes(data[*pos..*pos + 4].try_into().unwrap()) as usize;
    let n_children = u32::from_le_bytes(data[*pos + 4..*pos + 8].try_into().unwrap()) as usize;
    *pos += 8;

    let mut properties = BTreeMap::new();
    let mut node_name = String::new();

    for _ in 0..n_props {
        if *pos + 36 > data.len() {
            return Err(FwprepError::invalid(
                "devicetree",
                "truncated property header",
            ));
        }
        let raw_name = &data[*pos..*pos + 32];
        let name_end = raw_name.iter().position(|&b| b == 0).unwrap_or(32);
        let prop_name = String::from_utf8_lossy(&raw_name[..name_end]).to_string();
        let raw_len = u32::from_le_bytes(data[*pos + 32..*pos + 36].try_into().unwrap());
        let prop_len = (raw_len & 0x7FFF_FFFF) as usize;
        *pos += 36;

        if *pos + prop_len > data.len() {
            return Err(FwprepError::invalid(
                "devicetree",
                "truncated property value",
            ));
        }
        let val = data[*pos..*pos + prop_len].to_vec();
        let aligned = (prop_len + 3) & !3;
        *pos = (*pos + aligned).min(data.len());

        if prop_name == "name" {
            let trimmed = val.strip_suffix(&[0]).unwrap_or(&val);
            node_name = String::from_utf8_lossy(trimmed).to_string();
        }
        properties.insert(prop_name, val);
    }

    let mut children = Vec::with_capacity(n_children);
    for _ in 0..n_children {
        children.push(parse_dt_node(data, pos)?);
    }

    if node_name.is_empty() {
        node_name = "device-tree".to_string();
    }

    Ok(DeviceTreeNode {
        name: node_name,
        properties,
        children,
    })
}

/// Serialize a `DeviceTreeNode` into Apple's flat binary DeviceTree format (for tests/fixtures).
pub fn serialize_apple_devicetree(node: &DeviceTreeNode) -> Vec<u8> {
    let mut out = Vec::new();
    write_dt_node(&mut out, node);
    out
}

fn write_dt_node(out: &mut Vec<u8>, node: &DeviceTreeNode) {
    out.extend_from_slice(&(node.properties.len() as u32).to_le_bytes());
    out.extend_from_slice(&(node.children.len() as u32).to_le_bytes());
    for (k, v) in &node.properties {
        let mut name_buf = [0u8; 32];
        let bytes = k.as_bytes();
        let copy_len = bytes.len().min(31);
        name_buf[..copy_len].copy_from_slice(&bytes[..copy_len]);
        out.extend_from_slice(&name_buf);
        out.extend_from_slice(&(v.len() as u32).to_le_bytes());
        out.extend_from_slice(v);
        let pad = (4 - (v.len() % 4)) % 4;
        for _ in 0..pad {
            out.push(0);
        }
    }
    for child in &node.children {
        write_dt_node(out, child);
    }
}

/// Inject / normalize WSM virtual display framebuffer (`IOMobileFramebuffer`, 1920x1080 BGRA8)
/// and virtual HID input (`wsm-hid`) nodes into the DeviceTree.
pub fn inject_wsm_virtual_devices(root: &mut DeviceTreeNode) {
    let mut display = DeviceTreeNode::new("display0");
    display.set_prop_str("compatible", "wsm,display-framebuffer");
    display.set_prop_str("IONameMatch", "IOMobileFramebuffer");
    display.set_prop_str("device_type", "display");
    display.set_prop_u32("width", 1920);
    display.set_prop_u32("height", 1080);
    display.set_prop_u32("bytes-per-row", 1920 * 4);
    display.set_prop_u32("planes", 1);
    display.set_prop_str("pixel-format", "BGRA");

    let mut hid = DeviceTreeNode::new("wsm-hid");
    hid.set_prop_str("compatible", "wsm,virtual-hid");
    hid.set_prop_str("IONameMatch", "IOHIDDevice");
    hid.set_prop_str("Transport", "WSM");
    hid.set_prop_u32("KeyboardSupported", 1);
    hid.set_prop_u32("PointerSupported", 1);

    let arm_io = if let Some(existing) = root.find_by_name_mut("arm-io") {
        existing
    } else {
        root
    };

    if let Some(existing_disp) = arm_io.children.iter_mut().find(|c| c.name == "display0") {
        *existing_disp = display;
    } else {
        arm_io.children.push(display);
    }

    if let Some(existing_hid) = arm_io.children.iter_mut().find(|c| c.name == "wsm-hid") {
        *existing_hid = hid;
    } else {
        arm_io.children.push(hid);
    }
}

/// Compile a `DeviceTreeNode` into WSM's binary `registry.bin` (`WSMREG01`) with string pool
/// and flat parent/child node table.
pub fn serialize_registry_bin(root: &DeviceTreeNode) -> Vec<u8> {
    let mut flat_nodes: Vec<(&DeviceTreeNode, i32)> = Vec::new();
    flatten_nodes(root, -1, &mut flat_nodes);

    // Build deduplicated string pool
    let mut string_pool: Vec<String> = Vec::new();
    let mut string_index: BTreeMap<String, u32> = BTreeMap::new();
    let mut intern = |s: &str| -> u32 {
        if let Some(&idx) = string_index.get(s) {
            return idx;
        }
        let idx = string_pool.len() as u32;
        string_pool.push(s.to_string());
        string_index.insert(s.to_string(), idx);
        idx
    };

    let mut node_records = Vec::new();
    for (node, parent_idx) in &flat_nodes {
        let name_idx = intern(&node.name);
        let mut props = Vec::with_capacity(node.properties.len());
        for (k, v) in &node.properties {
            props.push((intern(k), v.as_slice()));
        }
        node_records.push((name_idx, *parent_idx, props));
    }

    let mut out = Vec::new();
    out.extend_from_slice(REGISTRY_MAGIC);
    out.extend_from_slice(&REGISTRY_VERSION.to_le_bytes());
    out.extend_from_slice(&(string_pool.len() as u32).to_le_bytes());
    out.extend_from_slice(&(node_records.len() as u32).to_le_bytes());

    for s in &string_pool {
        let b = s.as_bytes();
        out.extend_from_slice(&(b.len() as u32).to_le_bytes());
        out.extend_from_slice(b);
    }

    for (name_idx, parent_idx, props) in node_records {
        out.extend_from_slice(&name_idx.to_le_bytes());
        out.extend_from_slice(&parent_idx.to_le_bytes());
        out.extend_from_slice(&(props.len() as u32).to_le_bytes());
        for (k_idx, val) in props {
            out.extend_from_slice(&k_idx.to_le_bytes());
            out.extend_from_slice(&(val.len() as u32).to_le_bytes());
            out.extend_from_slice(val);
        }
    }

    out
}

fn flatten_nodes<'a>(
    node: &'a DeviceTreeNode,
    parent_idx: i32,
    out: &mut Vec<(&'a DeviceTreeNode, i32)>,
) {
    let my_idx = out.len() as i32;
    out.push((node, parent_idx));
    for child in &node.children {
        flatten_nodes(child, my_idx, out);
    }
}

/// Deserialize `registry.bin` (`WSMREG01`) back into a `DeviceTreeNode` tree.
pub fn deserialize_registry_bin(data: &[u8]) -> Result<DeviceTreeNode> {
    if data.len() < 20 || &data[0..8] != REGISTRY_MAGIC {
        return Err(FwprepError::invalid("registry", "missing WSMREG01 magic"));
    }
    let version = u32::from_le_bytes(data[8..12].try_into().unwrap());
    if version != REGISTRY_VERSION {
        return Err(FwprepError::unsupported(
            "registry",
            format!("unsupported registry version {version}"),
        ));
    }
    let string_count = u32::from_le_bytes(data[12..16].try_into().unwrap()) as usize;
    let node_count = u32::from_le_bytes(data[16..20].try_into().unwrap()) as usize;
    if node_count == 0 {
        return Err(FwprepError::invalid(
            "registry",
            "empty registry node table",
        ));
    }

    let mut pos = 20usize;
    let mut strings = Vec::with_capacity(string_count);
    for _ in 0..string_count {
        if pos + 4 > data.len() {
            return Err(FwprepError::invalid(
                "registry",
                "truncated string pool length",
            ));
        }
        let len = u32::from_le_bytes(data[pos..pos + 4].try_into().unwrap()) as usize;
        pos += 4;
        if pos + len > data.len() {
            return Err(FwprepError::invalid(
                "registry",
                "truncated string pool payload",
            ));
        }
        let s = String::from_utf8(data[pos..pos + len].to_vec())
            .map_err(|_| FwprepError::invalid("registry", "invalid UTF-8 in string pool"))?;
        strings.push(s);
        pos += len;
    }

    let mut nodes: Vec<(DeviceTreeNode, i32)> = Vec::with_capacity(node_count);
    for _ in 0..node_count {
        if pos + 12 > data.len() {
            return Err(FwprepError::invalid("registry", "truncated node header"));
        }
        let name_idx = u32::from_le_bytes(data[pos..pos + 4].try_into().unwrap()) as usize;
        let parent_idx = i32::from_le_bytes(data[pos + 4..pos + 8].try_into().unwrap());
        let prop_count = u32::from_le_bytes(data[pos + 8..pos + 12].try_into().unwrap()) as usize;
        pos += 12;

        let name = strings
            .get(name_idx)
            .ok_or_else(|| FwprepError::invalid("registry", "string pool index out of bounds"))?
            .clone();
        let mut properties = BTreeMap::new();
        for _ in 0..prop_count {
            if pos + 8 > data.len() {
                return Err(FwprepError::invalid(
                    "registry",
                    "truncated property header",
                ));
            }
            let k_idx = u32::from_le_bytes(data[pos..pos + 4].try_into().unwrap()) as usize;
            let v_len = u32::from_le_bytes(data[pos + 4..pos + 8].try_into().unwrap()) as usize;
            pos += 8;
            if pos + v_len > data.len() {
                return Err(FwprepError::invalid(
                    "registry",
                    "truncated property payload",
                ));
            }
            let key = strings
                .get(k_idx)
                .ok_or_else(|| {
                    FwprepError::invalid("registry", "property key index out of bounds")
                })?
                .clone();
            properties.insert(key, data[pos..pos + v_len].to_vec());
            pos += v_len;
        }
        nodes.push((
            DeviceTreeNode {
                name,
                properties,
                children: Vec::new(),
            },
            parent_idx,
        ));
    }

    // Reconstruct tree from flat list (reverse order so children move into parents cleanly)
    let mut children_by_parent: Vec<Vec<usize>> = vec![Vec::new(); node_count];
    for (idx, (_, parent)) in nodes.iter().enumerate() {
        if *parent >= 0 && (*parent as usize) < node_count {
            children_by_parent[*parent as usize].push(idx);
        }
    }

    fn build_subtree(
        idx: usize,
        slot: &mut [Option<DeviceTreeNode>],
        children_by_parent: &[Vec<usize>],
    ) -> DeviceTreeNode {
        let mut node = slot[idx].take().unwrap();
        for &c_idx in &children_by_parent[idx] {
            node.children
                .push(build_subtree(c_idx, slot, children_by_parent));
        }
        node
    }

    let mut slots: Vec<Option<DeviceTreeNode>> = nodes.into_iter().map(|(n, _)| Some(n)).collect();
    Ok(build_subtree(0, &mut slots, &children_by_parent))
}

/// End-to-end helper: parse IM4P file, inject virtual display & HID nodes, write `registry.bin`,
/// and optionally dump human-readable JSON.
pub fn build_registry_from_im4p(
    im4p_bytes: &[u8],
    out_bin: impl AsRef<Path>,
    dump_json: Option<&Path>,
) -> Result<DeviceTreeNode> {
    let (_ptype, raw_dt) = extract_im4p_payload(im4p_bytes)?;
    let mut root = parse_apple_devicetree(&raw_dt)?;
    inject_wsm_virtual_devices(&mut root);

    let bin = serialize_registry_bin(&root);
    if let Some(parent) = out_bin.as_ref().parent() {
        fs::create_dir_all(parent)?;
    }
    let mut f = File::create(out_bin)?;
    f.write_all(&bin)?;
    f.flush()?;

    if let Some(json_path) = dump_json {
        if let Some(parent) = json_path.parent() {
            fs::create_dir_all(parent)?;
        }
        let json = serde_json::to_string_pretty(&root)?;
        fs::write(json_path, json)?;
    }

    Ok(root)
}
