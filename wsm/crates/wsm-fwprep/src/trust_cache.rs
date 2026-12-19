//! The system volume's v2 static trust cache, without its IM4P envelope.
use std::fs;
use std::io::Write;
use std::path::Path;

use sha2::{Digest, Sha256, Sha384};

use crate::error::{FwprepError, Result};
use crate::ipsw::{IpswArchive, IpswManifest, StaticTrustCache};
use crate::manifest::PrepManifest;
use crate::registry::raw_im4p_payload;

pub const FILENAME: &str = "StaticTrustCache.bin";
const CONTEXT: &str = "StaticTrustCache";

/// Check the fixed-width layout and binary-search invariant before lookup.
pub fn validate_payload(payload: &[u8]) -> Result<usize> {
    let Some((header, entries)) = payload.split_at_checked(24) else {
        return Err(FwprepError::invalid(CONTEXT, "truncated header"));
    };
    let version = u32::from_le_bytes(header[..4].try_into().unwrap());
    if version != 2 {
        return Err(FwprepError::unsupported(
            CONTEXT,
            format!("version {version}"),
        ));
    }
    let count = u32::from_le_bytes(header[20..24].try_into().unwrap()) as usize;
    if count == 0 || count.checked_mul(24) != Some(entries.len()) {
        return Err(FwprepError::invalid(
            CONTEXT,
            "invalid entry count or payload length",
        ));
    }
    if !entries
        .chunks_exact(24)
        .map(|entry| &entry[..20])
        .is_sorted_by(|a, b| a < b)
    {
        return Err(FwprepError::invalid(
            CONTEXT,
            "CDHashes must be strictly increasing",
        ));
    }
    Ok(count)
}

/// Check the raw payload against the prepared runtime manifest.
pub fn verify_payload(payload: &[u8], expected_sha256: &str) -> Result<usize> {
    if format!("{:x}", Sha256::digest(payload)) != expected_sha256 {
        return Err(FwprepError::integrity(CONTEXT, "payload SHA-256 mismatch"));
    }
    validate_payload(payload)
}

pub(crate) fn extract(archive: &mut IpswArchive, asset: &StaticTrustCache) -> Result<Vec<u8>> {
    let im4p = archive.read_entry_bounded(&asset.path, 16 << 20)?;
    // BuildManifest covers the whole IM4P, including its ASN.1 header.
    if <[u8; 48]>::from(Sha384::digest(&im4p)) != asset.digest {
        return Err(FwprepError::integrity(
            CONTEXT,
            "BuildManifest SHA-384 mismatch",
        ));
    }
    let (kind, payload) = raw_im4p_payload(&im4p)?;
    if kind != "trst" {
        return Err(FwprepError::invalid(CONTEXT, "expected IM4P type trst"));
    }
    validate_payload(payload)?;
    Ok(payload.to_vec())
}

fn atomic_write(path: &Path, data: &[u8]) -> Result<()> {
    let mut tmp = tempfile::NamedTempFile::new_in(path.parent().unwrap())?;
    tmp.write_all(data)?;
    tmp.persist(path).map_err(|e| e.error)?;
    Ok(())
}

pub(crate) fn install(dir: &Path, payload: &[u8]) -> Result<String> {
    atomic_write(&dir.join(FILENAME), payload)?;
    Ok(format!("{:x}", Sha256::digest(payload)))
}

pub(crate) fn check_identity(prepared: &PrepManifest, source: &IpswManifest) -> Result<()> {
    if source.product_version.is_empty()
        || source.product_build_version.is_empty()
        || source.product_version == "unknown"
        || source.product_build_version == "unknown"
        || prepared.product_version != source.product_version
        || prepared.product_build_version != source.product_build_version
        || !prepared
            .device_class
            .eq_ignore_ascii_case(&source.device_class)
    {
        return Err(FwprepError::integrity(
            CONTEXT,
            format!(
                "runtime {} ({}) {} does not match IPSW {} ({}) {}",
                prepared.product_version,
                prepared.product_build_version,
                prepared.device_class,
                source.product_version,
                source.product_build_version,
                source.device_class
            ),
        ));
    }
    Ok(())
}

/// Add only the trust cache and its digest to an existing prepared runtime.
/// Preserve any metadata written by newer fwprep versions.
pub fn add_to_runtime(ipsw: &Path, dir: &Path) -> Result<usize> {
    let manifest_path = dir.join("manifest.json");
    let bytes = fs::read(&manifest_path)?;
    let prepared: PrepManifest = serde_json::from_slice(&bytes)?;
    let mut archive = IpswArchive::open(ipsw)?;
    let source = archive.parse_manifest(&prepared.device_class)?;
    check_identity(&prepared, &source)?;
    let asset = source
        .static_trust_cache
        .ok_or_else(|| FwprepError::NotFound(CONTEXT.into()))?;
    let payload = extract(&mut archive, &asset)?;
    let count = match &prepared.static_trust_cache_sha256 {
        Some(expected) => verify_payload(&payload, expected)?,
        None => validate_payload(&payload)?,
    };
    let sha256 = install(dir, &payload)?;
    if prepared.static_trust_cache_sha256.is_none() {
        let mut json: serde_json::Value = serde_json::from_slice(&bytes)?;
        json["static_trust_cache_sha256"] = sha256.into();
        atomic_write(&manifest_path, &serde_json::to_vec_pretty(&json)?)?;
    }
    Ok(count)
}
