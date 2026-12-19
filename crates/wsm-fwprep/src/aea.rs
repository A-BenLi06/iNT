use std::collections::{BTreeMap, VecDeque};
use std::io::{Read, Seek, SeekFrom, Write};

use aes::Aes256;
use aes_gcm::aead::{Aead, KeyInit as AeadKeyInit, Payload};
use aes_gcm::{Aes256Gcm, Nonce as GcmNonce};
use base64::Engine as _;
use ctr::cipher::{KeyIvInit, StreamCipher};
use flate2::read::ZlibDecoder;
use hkdf::Hkdf;
use hmac::{Hmac, Mac};
use p256::ecdh::diffie_hellman;
use p256::elliptic_curve::sec1::ToEncodedPoint;
use p256::pkcs8::DecodePrivateKey;
use p256::{PublicKey, SecretKey};
use sha2::{Digest, Sha256};

use crate::codec::lzfse::{decompress_lzfse, decompress_lzvn};
use crate::dmg::BlockReader;
use crate::error::{FwprepError, Result};

type HmacSha256 = Hmac<Sha256>;
type Aes256Ctr = ctr::Ctr128BE<Aes256>;

pub const AEA_MAGIC: &[u8; 4] = b"AEA1";

/// AEA profile IDs.
pub const PROFILE_HKDF_SHA256_HMAC_NONE_ECDSA_P256: u32 = 0;
pub const PROFILE_HKDF_SHA256_AESCTR_HMAC_SYMMETRIC_NONE: u32 = 1;
pub const PROFILE_HKDF_SHA256_AESCTR_HMAC_ECDHE_P256: u32 = 3;

/// Compression algorithms inside AEA Root Header.
pub const AEA_COMP_NONE: u8 = b'-';
pub const AEA_COMP_LZ4: u8 = b'4';
pub const AEA_COMP_LZFSE: u8 = b'e';
pub const AEA_COMP_LZMA: u8 = b'x';
pub const AEA_COMP_ZLIB: u8 = b'z';
pub const AEA_COMP_LZVN: u8 = b'f';

#[derive(Debug, Clone)]
pub struct AeaPrologue {
    pub profile_id: u32,
    pub scrypt_strength: u8,
    pub auth_data_len: u32,
    pub auth_data: Vec<u8>,
    pub auth_kv: BTreeMap<String, Vec<u8>>,
    pub header_end_offset: usize,
}

#[derive(Debug, Clone)]
pub struct AeaRootHeader {
    pub raw_size: u64,
    pub container_size: u64,
    pub segment_size: u32,
    pub segments_per_cluster: u32,
    pub compression_algorithm: u8,
    pub checksum_algorithm: u8,
}

/// Key material that can unlock an AEA container.
#[derive(Debug, Clone)]
pub enum AeaKeySource {
    /// Direct 32-byte symmetric key (from `--aea-key` or local cache).
    SymmetricKey([u8; 32]),
    /// Raw P-256 private scalar (32 bytes) for HPKE unwrapping of `com.apple.wkms.fcs-response`.
    FcsPrivateKey([u8; 32]),
}

/// Parse a PKCS#8 PEM P-256 private key (as returned by Apple `com.apple.wkms.fcs-key-url`)
/// into a 32-byte raw private scalar.
pub fn parse_fcs_pem_private_key(pem: &str) -> Result<[u8; 32]> {
    let trimmed = pem.trim();
    // Some Apple WKMS endpoints return raw base64 DER or PEM; support both.
    let sk = if trimmed.contains("-----BEGIN") {
        SecretKey::from_pkcs8_pem(trimmed)
            .map_err(|e| FwprepError::invalid("aea-fcs", format!("invalid PKCS#8 PEM key: {e}")))?
    } else {
        let der = base64::engine::general_purpose::STANDARD
            .decode(trimmed)
            .map_err(|e| FwprepError::invalid("aea-fcs", format!("invalid base64 FCS key: {e}")))?;
        SecretKey::from_pkcs8_der(&der)
            .or_else(|_| SecretKey::from_sec1_der(&der))
            .map_err(|e| FwprepError::invalid("aea-fcs", format!("invalid DER FCS key: {e}")))?
    };
    let bytes = sk.to_bytes();
    let mut out = [0u8; 32];
    out.copy_from_slice(&bytes);
    Ok(out)
}

/// Parse hex or base64 encoded 32-byte key from CLI.
pub fn parse_aea_key_str(s: &str) -> Result<[u8; 32]> {
    let trimmed = s.trim();
    if trimmed.len() == 64 && trimmed.bytes().all(|b| b.is_ascii_hexdigit()) {
        let mut out = [0u8; 32];
        for i in 0..32 {
            out[i] = u8::from_str_radix(&trimmed[i * 2..i * 2 + 2], 16)
                .map_err(|_| FwprepError::invalid("aea", "invalid hex key"))?;
        }
        return Ok(out);
    }
    let decoded = base64::engine::general_purpose::STANDARD
        .decode(trimmed)
        .map_err(|_| FwprepError::invalid("aea", "key must be 64-char hex or base64 (32 bytes)"))?;
    if decoded.len() != 32 {
        return Err(FwprepError::invalid(
            "aea",
            format!("decoded AEA key length {} != 32", decoded.len()),
        ));
    }
    let mut out = [0u8; 32];
    out.copy_from_slice(&decoded);
    Ok(out)
}

/// Parse the unencrypted AEA1 prologue and its key/value Auth Data section.
pub fn parse_aea_prologue(data: &[u8]) -> Result<AeaPrologue> {
    if data.len() < 12 || &data[0..4] != AEA_MAGIC {
        return Err(FwprepError::invalid("aea", "missing AEA1 magic"));
    }
    let profile_and_scrypt = u32::from_le_bytes(data[4..8].try_into().unwrap());
    let profile_id = profile_and_scrypt & 0x00FF_FFFF;
    let scrypt_strength = (profile_and_scrypt >> 24) as u8;
    let auth_data_len = u32::from_le_bytes(data[8..12].try_into().unwrap());

    let auth_end = 12usize
        .checked_add(auth_data_len as usize)
        .ok_or_else(|| FwprepError::invalid("aea", "auth_data_len overflow"))?;
    if auth_end > data.len() {
        return Err(FwprepError::invalid("aea", "truncated auth_data"));
    }

    let auth_data = data[12..auth_end].to_vec();
    let auth_kv = parse_auth_data_kv(&auth_data);

    Ok(AeaPrologue {
        profile_id,
        scrypt_strength,
        auth_data_len,
        auth_data,
        auth_kv,
        header_end_offset: auth_end,
    })
}

fn parse_auth_data_kv(auth_data: &[u8]) -> BTreeMap<String, Vec<u8>> {
    let mut map = BTreeMap::new();
    let mut pos = 0usize;
    while pos + 4 <= auth_data.len() {
        let entry_len = u32::from_le_bytes(auth_data[pos..pos + 4].try_into().unwrap()) as usize;
        if entry_len < 4 || pos + entry_len > auth_data.len() {
            break;
        }
        let body = &auth_data[pos + 4..pos + entry_len];
        if let Some(nul) = body.iter().position(|&b| b == 0)
            && let Ok(key) = std::str::from_utf8(&body[..nul])
        {
            map.insert(key.to_string(), body[nul + 1..].to_vec());
        }
        pos += entry_len;
    }
    map
}

/// Unwrap an HPKE Base-mode (DHKEM P-256 + HKDF-SHA256 + AES-256-GCM) ciphertext
/// as used by Apple `com.apple.wkms.fcs-response`.
pub fn hpke_p256_open_base(
    recipient_priv_scalar: &[u8; 32],
    enc_uncompressed_pubkey: &[u8],
    info: &[u8],
    aad: &[u8],
    ciphertext_and_tag: &[u8],
) -> Result<Vec<u8>> {
    let sk = SecretKey::from_slice(recipient_priv_scalar)
        .map_err(|e| FwprepError::invalid("aea-hpke", format!("invalid P-256 private key: {e}")))?;
    let pk_r = sk.public_key();
    let pk_e = PublicKey::from_sec1_bytes(enc_uncompressed_pubkey)
        .map_err(|e| FwprepError::invalid("aea-hpke", format!("invalid ephemeral pubkey: {e}")))?;

    let shared = diffie_hellman(sk.to_nonzero_scalar(), pk_e.as_affine());
    let dh = shared.raw_secret_bytes();

    // RFC 9180 DHKEM(P-256, HKDF-SHA256): suite_id = "KEM\x00\x10"
    let kem_suite_id = b"KEM\x00\x10";
    let pk_r_bytes = pk_r.to_encoded_point(false);
    let mut kem_context =
        Vec::with_capacity(enc_uncompressed_pubkey.len() + pk_r_bytes.as_bytes().len());
    kem_context.extend_from_slice(enc_uncompressed_pubkey);
    kem_context.extend_from_slice(pk_r_bytes.as_bytes());

    let eae_prk = hpke_labeled_extract(b"", kem_suite_id, b"eae_prk", dh.as_slice());
    let shared_secret =
        hpke_labeled_expand(&eae_prk, kem_suite_id, b"shared_secret", &kem_context, 32)?;

    // HPKE suite_id = "HPKE" || kem_id(0x0010) || kdf_id(0x0001) || aead_id(0x0002 = AES-256-GCM)
    let hpke_suite_id = b"HPKE\x00\x10\x00\x01\x00\x02";
    let psk_id_hash = hpke_labeled_extract(b"", hpke_suite_id, b"psk_id_hash", b"");
    let info_hash = hpke_labeled_extract(b"", hpke_suite_id, b"info_hash", info);

    let mut ks_context = Vec::with_capacity(1 + 32 + 32);
    ks_context.push(0x00); // mode_base
    ks_context.extend_from_slice(&psk_id_hash);
    ks_context.extend_from_slice(&info_hash);

    let secret = hpke_labeled_extract(&shared_secret, hpke_suite_id, b"secret", b"");
    let key = hpke_labeled_expand(&secret, hpke_suite_id, b"key", &ks_context, 32)?;
    let base_nonce = hpke_labeled_expand(&secret, hpke_suite_id, b"base_nonce", &ks_context, 12)?;

    let cipher = Aes256Gcm::new_from_slice(&key)
        .map_err(|_| FwprepError::invalid("aea-hpke", "invalid AES-256-GCM key"))?;
    let nonce = GcmNonce::from_slice(&base_nonce);
    cipher
        .decrypt(
            nonce,
            Payload {
                msg: ciphertext_and_tag,
                aad,
            },
        )
        .map_err(|_| FwprepError::integrity("aea-hpke", "HPKE AES-256-GCM decryption failed"))
}

/// Seal a plaintext with HPKE Base-mode (DHKEM P-256 + HKDF-SHA256 + AES-256-GCM) using a caller-supplied
/// ephemeral private key (deterministic for tests/fixtures).
pub fn hpke_p256_seal_base(
    recipient_pubkey_sec1: &[u8],
    ephemeral_priv_scalar: &[u8; 32],
    info: &[u8],
    aad: &[u8],
    plaintext: &[u8],
) -> Result<(Vec<u8>, Vec<u8>)> {
    let sk_e = SecretKey::from_slice(ephemeral_priv_scalar)
        .map_err(|e| FwprepError::invalid("aea-hpke", format!("invalid ephemeral key: {e}")))?;
    let pk_e = sk_e.public_key();
    let pk_e_bytes = pk_e.to_encoded_point(false).as_bytes().to_vec();
    let pk_r = PublicKey::from_sec1_bytes(recipient_pubkey_sec1)
        .map_err(|e| FwprepError::invalid("aea-hpke", format!("invalid recipient pubkey: {e}")))?;

    let shared = diffie_hellman(sk_e.to_nonzero_scalar(), pk_r.as_affine());
    let dh = shared.raw_secret_bytes();

    let kem_suite_id = b"KEM\x00\x10";
    let mut kem_context = Vec::with_capacity(pk_e_bytes.len() + recipient_pubkey_sec1.len());
    kem_context.extend_from_slice(&pk_e_bytes);
    kem_context.extend_from_slice(recipient_pubkey_sec1);

    let eae_prk = hpke_labeled_extract(b"", kem_suite_id, b"eae_prk", dh.as_slice());
    let shared_secret =
        hpke_labeled_expand(&eae_prk, kem_suite_id, b"shared_secret", &kem_context, 32)?;

    let hpke_suite_id = b"HPKE\x00\x10\x00\x01\x00\x02";
    let psk_id_hash = hpke_labeled_extract(b"", hpke_suite_id, b"psk_id_hash", b"");
    let info_hash = hpke_labeled_extract(b"", hpke_suite_id, b"info_hash", info);

    let mut ks_context = Vec::with_capacity(1 + 32 + 32);
    ks_context.push(0x00);
    ks_context.extend_from_slice(&psk_id_hash);
    ks_context.extend_from_slice(&info_hash);

    let secret = hpke_labeled_extract(&shared_secret, hpke_suite_id, b"secret", b"");
    let key = hpke_labeled_expand(&secret, hpke_suite_id, b"key", &ks_context, 32)?;
    let base_nonce = hpke_labeled_expand(&secret, hpke_suite_id, b"base_nonce", &ks_context, 12)?;

    let cipher = Aes256Gcm::new_from_slice(&key)
        .map_err(|_| FwprepError::invalid("aea-hpke", "invalid AES-256-GCM key"))?;
    let nonce = GcmNonce::from_slice(&base_nonce);
    let ct = cipher
        .encrypt(
            nonce,
            Payload {
                msg: plaintext,
                aad,
            },
        )
        .map_err(|_| FwprepError::integrity("aea-hpke", "HPKE AES-256-GCM encryption failed"))?;
    Ok((pk_e_bytes, ct))
}

fn hpke_labeled_extract(salt: &[u8], suite_id: &[u8], label: &[u8], ikm: &[u8]) -> [u8; 32] {
    let mut labeled_ikm = Vec::with_capacity(7 + suite_id.len() + label.len() + ikm.len());
    labeled_ikm.extend_from_slice(b"HPKE-v1");
    labeled_ikm.extend_from_slice(suite_id);
    labeled_ikm.extend_from_slice(label);
    labeled_ikm.extend_from_slice(ikm);
    let (prk, _) = Hkdf::<Sha256>::extract(Some(salt), &labeled_ikm);
    prk.into()
}

fn hpke_labeled_expand(
    prk: &[u8; 32],
    suite_id: &[u8],
    label: &[u8],
    info: &[u8],
    len: usize,
) -> Result<Vec<u8>> {
    let hk = Hkdf::<Sha256>::from_prk(prk)
        .map_err(|_| FwprepError::invalid("aea-hpke", "invalid HKDF PRK"))?;
    let mut labeled_info = Vec::with_capacity(2 + 7 + suite_id.len() + label.len() + info.len());
    labeled_info.extend_from_slice(&(len as u16).to_be_bytes());
    labeled_info.extend_from_slice(b"HPKE-v1");
    labeled_info.extend_from_slice(suite_id);
    labeled_info.extend_from_slice(label);
    labeled_info.extend_from_slice(info);
    let mut out = vec![0u8; len];
    hk.expand(&labeled_info, &mut out)
        .map_err(|_| FwprepError::invalid("aea-hpke", "HKDF expand failed"))?;
    Ok(out)
}

fn hkdf_derive(prk_ikm: &[u8], salt: &[u8], info: &[u8], out_len: usize) -> Result<Vec<u8>> {
    let hk = Hkdf::<Sha256>::new(if salt.is_empty() { None } else { Some(salt) }, prk_ikm);
    let mut out = vec![0u8; out_len];
    hk.expand(info, &mut out)
        .map_err(|_| FwprepError::invalid("aea", "HKDF expand failed"))?;
    Ok(out)
}

fn compute_aea_hmac(key: &[u8], salt_parts: &[&[u8]], payload: &[u8]) -> Result<[u8; 32]> {
    let mut mac = <HmacSha256 as Mac>::new_from_slice(key)
        .map_err(|_| FwprepError::invalid("aea", "invalid HMAC key"))?;
    let mut salt_len: u64 = 0;
    for part in salt_parts {
        mac.update(part);
        salt_len += part.len() as u64;
    }
    mac.update(payload);
    mac.update(&salt_len.to_le_bytes());
    let res = mac.finalize().into_bytes();
    let mut out = [0u8; 32];
    out.copy_from_slice(&res);
    Ok(out)
}

fn segment_checksum_size(checksum_algorithm: u8) -> Result<usize> {
    match checksum_algorithm {
        0 => Ok(0),
        1 => Ok(8),
        2 => Ok(32),
        other => Err(FwprepError::unsupported(
            "aea",
            format!("unsupported AEA checksum algorithm {other}"),
        )),
    }
}

fn derive_root_keys(main_key: &[u8; 32]) -> Result<([u8; 32], [u8; 32], [u8; 16])> {
    let okm = hkdf_derive(main_key, b"", b"AEA_RHEK", 80)?;
    let mut hmac_key = [0u8; 32];
    let mut enc_key = [0u8; 32];
    let mut iv = [0u8; 16];
    hmac_key.copy_from_slice(&okm[0..32]);
    enc_key.copy_from_slice(&okm[32..64]);
    iv.copy_from_slice(&okm[64..80]);
    Ok((hmac_key, enc_key, iv))
}

fn derive_cluster_key(main_key: &[u8; 32], cluster_index: u32) -> Result<[u8; 32]> {
    let mut info = Vec::with_capacity(10);
    info.extend_from_slice(b"AEA_CK");
    info.extend_from_slice(&cluster_index.to_le_bytes());
    let okm = hkdf_derive(main_key, b"", &info, 32)?;
    let mut out = [0u8; 32];
    out.copy_from_slice(&okm);
    Ok(out)
}

fn derive_cluster_header_keys(cluster_key: &[u8; 32]) -> Result<([u8; 32], [u8; 32], [u8; 16])> {
    let okm = hkdf_derive(cluster_key, b"", b"AEA_CHEK", 80)?;
    let mut hmac_key = [0u8; 32];
    let mut enc_key = [0u8; 32];
    let mut iv = [0u8; 16];
    hmac_key.copy_from_slice(&okm[0..32]);
    enc_key.copy_from_slice(&okm[32..64]);
    iv.copy_from_slice(&okm[64..80]);
    Ok((hmac_key, enc_key, iv))
}

fn derive_segment_keys(
    cluster_key: &[u8; 32],
    segment_index: u32,
) -> Result<([u8; 32], [u8; 32], [u8; 16])> {
    let mut info = Vec::with_capacity(10);
    info.extend_from_slice(b"AEA_SK");
    info.extend_from_slice(&segment_index.to_le_bytes());
    let okm = hkdf_derive(cluster_key, b"", &info, 80)?;
    let mut hmac_key = [0u8; 32];
    let mut enc_key = [0u8; 32];
    let mut iv = [0u8; 16];
    hmac_key.copy_from_slice(&okm[0..32]);
    enc_key.copy_from_slice(&okm[32..64]);
    iv.copy_from_slice(&okm[64..80]);
    Ok((hmac_key, enc_key, iv))
}

/// Decrypt an AEA1 container (Profile 1 Symmetric AES-256-CTR + HMAC-SHA256) and stream the
/// decompressed inner payload (e.g. Cryptex `.dmg`) into `writer`.
pub fn decrypt_aea_to_writer<W: Write>(
    aea_bytes: &[u8],
    key_source: &AeaKeySource,
    writer: &mut W,
) -> Result<AeaRootHeader> {
    let prologue = parse_aea_prologue(aea_bytes)?;
    let sym_key = resolve_symmetric_key(&prologue, key_source)?;

    let mut pos = prologue.header_end_offset;
    // Salt (32 bytes)
    if pos + 32 > aea_bytes.len() {
        return Err(FwprepError::invalid("aea", "truncated main key salt"));
    }
    let salt = &aea_bytes[pos..pos + 32];
    pos += 32;

    // Derive Main Key = HKDF(sym_key, salt, "AEA_AMK" || profile_le4)
    let mut amk_info = Vec::with_capacity(11);
    amk_info.extend_from_slice(b"AEA_AMK");
    amk_info.extend_from_slice(&prologue.profile_id.to_le_bytes());
    let main_key_vec = hkdf_derive(&sym_key, salt, &amk_info, 32)?;
    let mut main_key = [0u8; 32];
    main_key.copy_from_slice(&main_key_vec);

    // Root Header: 32-byte HMAC + 48-byte encrypted root header + 32-byte first cluster header HMAC
    if pos + 32 + 48 + 32 > aea_bytes.len() {
        return Err(FwprepError::invalid("aea", "truncated root header"));
    }
    let root_hmac_expected = &aea_bytes[pos..pos + 32];
    let root_enc = &aea_bytes[pos + 32..pos + 80];
    let cluster0_hmac_expected = &aea_bytes[pos + 80..pos + 112];
    pos += 112;

    let (root_hmac_key, root_enc_key, root_iv) = derive_root_keys(&main_key)?;
    let root_hmac_actual = compute_aea_hmac(
        &root_hmac_key,
        &[cluster0_hmac_expected, &prologue.auth_data],
        root_enc,
    )?;
    if root_hmac_actual.as_slice() != root_hmac_expected {
        return Err(FwprepError::integrity(
            "aea",
            "Root Header HMAC-SHA256 verification failed (wrong key or corrupted container)",
        ));
    }

    let mut root_plain = root_enc.to_vec();
    let mut cipher = Aes256Ctr::new(&root_enc_key.into(), &root_iv.into());
    cipher.apply_keystream(&mut root_plain);

    let root = AeaRootHeader {
        raw_size: u64::from_le_bytes(root_plain[0..8].try_into().unwrap()),
        container_size: u64::from_le_bytes(root_plain[8..16].try_into().unwrap()),
        segment_size: u32::from_le_bytes(root_plain[16..20].try_into().unwrap()),
        segments_per_cluster: u32::from_le_bytes(root_plain[20..24].try_into().unwrap()),
        compression_algorithm: root_plain[24],
        checksum_algorithm: root_plain[25],
    };

    if root.segments_per_cluster == 0 || root.segment_size == 0 {
        return Err(FwprepError::invalid(
            "aea",
            "invalid segment_size or segments_per_cluster == 0",
        ));
    }

    let checksum_size = segment_checksum_size(root.checksum_algorithm)?;
    let seg_hdr_stride = 8 + checksum_size;

    let mut expected_cluster_hmac = [0u8; 32];
    expected_cluster_hmac.copy_from_slice(cluster0_hmac_expected);

    let mut total_written = 0u64;
    let mut cluster_idx = 0u32;

    while total_written < root.raw_size {
        let spc = root.segments_per_cluster as usize;
        let seg_headers_len = spc * seg_hdr_stride;
        let next_cluster_hmac_len = 32;
        let seg_hmacs_len = spc * 32;
        let macs_len = next_cluster_hmac_len + seg_hmacs_len;
        let cluster_hdr_total = seg_headers_len + macs_len;
        if pos + cluster_hdr_total > aea_bytes.len() {
            return Err(FwprepError::invalid(
                "aea",
                format!("truncated cluster {cluster_idx} header"),
            ));
        }
        let enc_headers = &aea_bytes[pos..pos + seg_headers_len];
        let macs = &aea_bytes[pos + seg_headers_len..pos + cluster_hdr_total];
        pos += cluster_hdr_total;

        let cluster_key = derive_cluster_key(&main_key, cluster_idx)?;
        let (ch_hmac_key, ch_enc_key, ch_iv) = derive_cluster_header_keys(&cluster_key)?;
        let actual_ch_hmac = compute_aea_hmac(&ch_hmac_key, &[macs], enc_headers)?;
        if actual_ch_hmac != expected_cluster_hmac {
            return Err(FwprepError::integrity(
                "aea",
                format!("cluster {cluster_idx} header HMAC verification failed"),
            ));
        }

        let mut ch_plain = enc_headers.to_vec();
        let mut ch_cipher = Aes256Ctr::new(&ch_enc_key.into(), &ch_iv.into());
        ch_cipher.apply_keystream(&mut ch_plain);

        expected_cluster_hmac.copy_from_slice(&macs[0..32]);

        for seg_idx in 0..spc {
            if total_written >= root.raw_size {
                break;
            }
            let sh_off = seg_idx * seg_hdr_stride;
            let seg_raw_size =
                u32::from_le_bytes(ch_plain[sh_off..sh_off + 4].try_into().unwrap()) as usize;
            let seg_comp_size =
                u32::from_le_bytes(ch_plain[sh_off + 4..sh_off + 8].try_into().unwrap()) as usize;
            if seg_raw_size == 0 && seg_comp_size == 0 {
                break;
            }
            let seg_hmac_off = 32 + seg_idx * 32;
            let seg_hmac_expected = &macs[seg_hmac_off..seg_hmac_off + 32];

            if pos + seg_comp_size > aea_bytes.len() {
                return Err(FwprepError::invalid(
                    "aea",
                    format!("truncated segment {cluster_idx}:{seg_idx}"),
                ));
            }
            let seg_enc = &aea_bytes[pos..pos + seg_comp_size];
            pos += seg_comp_size;

            let (s_hmac_key, s_enc_key, s_iv) = derive_segment_keys(&cluster_key, seg_idx as u32)?;
            let actual_seg_hmac = compute_aea_hmac(&s_hmac_key, &[], seg_enc)?;
            if actual_seg_hmac.as_slice() != seg_hmac_expected {
                return Err(FwprepError::integrity(
                    "aea",
                    format!("segment {cluster_idx}:{seg_idx} HMAC verification failed"),
                ));
            }

            let mut seg_plain = seg_enc.to_vec();
            let mut seg_cipher = Aes256Ctr::new(&s_enc_key.into(), &s_iv.into());
            seg_cipher.apply_keystream(&mut seg_plain);

            let decompressed = if seg_comp_size == seg_raw_size {
                seg_plain
            } else {
                decompress_segment(root.compression_algorithm, &seg_plain, seg_raw_size)?
            };

            if decompressed.len() != seg_raw_size {
                return Err(FwprepError::invalid(
                    "aea",
                    format!(
                        "segment {cluster_idx}:{seg_idx} size mismatch: expected {seg_raw_size}, got {}",
                        decompressed.len()
                    ),
                ));
            }
            writer.write_all(&decompressed)?;
            total_written += seg_raw_size as u64;
        }

        cluster_idx += 1;
    }

    writer.flush()?;
    Ok(root)
}

fn resolve_symmetric_key(prologue: &AeaPrologue, source: &AeaKeySource) -> Result<[u8; 32]> {
    match source {
        AeaKeySource::SymmetricKey(k) => Ok(*k),
        AeaKeySource::FcsPrivateKey(priv_scalar) => {
            let fcs_resp = prologue
                .auth_kv
                .get("com.apple.wkms.fcs-response")
                .ok_or_else(|| {
                    FwprepError::NotFound(
                        "com.apple.wkms.fcs-response not present in AEA auth data".into(),
                    )
                })?;
            // Format: JSON {"enc-request": base64(65-byte SEC1 pubkey), "wrapped-key": base64(ct+tag)}
            let v: serde_json::Value = serde_json::from_slice(fcs_resp)?;
            let enc_b64 = v
                .get("enc-request")
                .and_then(|x| x.as_str())
                .ok_or_else(|| {
                    FwprepError::invalid("aea", "missing enc-request in fcs-response")
                })?;
            let wrapped_b64 = v
                .get("wrapped-key")
                .and_then(|x| x.as_str())
                .ok_or_else(|| {
                    FwprepError::invalid("aea", "missing wrapped-key in fcs-response")
                })?;
            let enc = base64::engine::general_purpose::STANDARD
                .decode(enc_b64)
                .map_err(|_| FwprepError::invalid("aea", "invalid base64 enc-request"))?;
            let wrapped = base64::engine::general_purpose::STANDARD
                .decode(wrapped_b64)
                .map_err(|_| FwprepError::invalid("aea", "invalid base64 wrapped-key"))?;
            let key_bytes = hpke_p256_open_base(priv_scalar, &enc, b"", b"", &wrapped)?;
            if key_bytes.len() != 32 {
                return Err(FwprepError::invalid(
                    "aea",
                    format!("unwrapped FCS key length {} != 32", key_bytes.len()),
                ));
            }
            let mut key = [0u8; 32];
            key.copy_from_slice(&key_bytes);
            Ok(key)
        }
    }
}

fn decompress_segment(algo: u8, data: &[u8], expected_raw: usize) -> Result<Vec<u8>> {
    match algo {
        AEA_COMP_NONE => Ok(data.to_vec()),
        AEA_COMP_LZFSE => decompress_lzfse(data),
        AEA_COMP_LZVN => decompress_lzvn(data, Some(expected_raw)),
        AEA_COMP_ZLIB => {
            let mut dec = ZlibDecoder::new(data);
            let mut out = Vec::with_capacity(expected_raw);
            dec.read_to_end(&mut out)?;
            Ok(out)
        }
        other => Err(FwprepError::unsupported(
            "aea",
            format!("unsupported AEA compression algorithm '{}'", other as char),
        )),
    }
}

/// Build an AEA1 Profile-1 container for deterministic testing & synthetic fixtures.
pub fn encrypt_aea_profile1(
    raw_payload: &[u8],
    sym_key: &[u8; 32],
    auth_kv: &BTreeMap<String, Vec<u8>>,
    compression_algorithm: u8,
    segment_size: usize,
    segments_per_cluster: usize,
) -> Result<Vec<u8>> {
    let mut auth_data = Vec::new();
    for (k, v) in auth_kv {
        let entry_len = (4 + k.len() + 1 + v.len()) as u32;
        auth_data.extend_from_slice(&entry_len.to_le_bytes());
        auth_data.extend_from_slice(k.as_bytes());
        auth_data.push(0);
        auth_data.extend_from_slice(v);
    }

    let profile_id = PROFILE_HKDF_SHA256_AESCTR_HMAC_SYMMETRIC_NONE;
    let salt: [u8; 32] = Sha256::digest(b"wsm-fwprep-synthetic-aea-salt").into();

    let mut amk_info = Vec::with_capacity(11);
    amk_info.extend_from_slice(b"AEA_AMK");
    amk_info.extend_from_slice(&profile_id.to_le_bytes());
    let main_key_vec = hkdf_derive(sym_key, &salt, &amk_info, 32)?;
    let mut main_key = [0u8; 32];
    main_key.copy_from_slice(&main_key_vec);

    let chunks: Vec<&[u8]> = if raw_payload.is_empty() {
        vec![]
    } else {
        raw_payload.chunks(segment_size).collect()
    };
    let n_clusters = chunks.len().div_ceil(segments_per_cluster).max(1);

    // Build clusters in reverse so each cluster header can commit to the next cluster's HMAC.
    let mut cluster_blobs: Vec<Vec<u8>> = vec![Vec::new(); n_clusters];
    let mut next_cluster_hmac = [0u8; 32];

    for c_idx in (0..n_clusters).rev() {
        let cluster_key = derive_cluster_key(&main_key, c_idx as u32)?;
        let (ch_hmac_key, ch_enc_key, ch_iv) = derive_cluster_header_keys(&cluster_key)?;

        let seg_hdr_stride = 8usize; // checksum_algorithm = 0 (0-byte checksum)
        let mut seg_headers = vec![0u8; segments_per_cluster * seg_hdr_stride];
        let mut seg_hmacs = vec![0u8; segments_per_cluster * 32];
        let mut seg_ciphertexts = Vec::new();

        for s_idx in 0..segments_per_cluster {
            let global_idx = c_idx * segments_per_cluster + s_idx;
            if global_idx >= chunks.len() {
                break;
            }
            let raw_seg = chunks[global_idx];
            let comp_seg = match compression_algorithm {
                AEA_COMP_NONE => raw_seg.to_vec(),
                AEA_COMP_LZFSE => crate::codec::lzfse::encode_lzfse_uncompressed(raw_seg),
                AEA_COMP_LZVN => crate::codec::lzfse::encode_lzvn_literals(raw_seg),
                AEA_COMP_ZLIB => {
                    let mut enc =
                        flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::fast());
                    enc.write_all(raw_seg)?;
                    enc.finish()?
                }
                _ => return Err(FwprepError::unsupported("aea", "unsupported encoder algo")),
            };

            let (s_hmac_key, s_enc_key, s_iv) = derive_segment_keys(&cluster_key, s_idx as u32)?;
            let mut enc_seg = comp_seg;
            let mut seg_cipher = Aes256Ctr::new(&s_enc_key.into(), &s_iv.into());
            seg_cipher.apply_keystream(&mut enc_seg);
            let seg_hmac = compute_aea_hmac(&s_hmac_key, &[], &enc_seg)?;

            let sh_off = s_idx * seg_hdr_stride;
            seg_headers[sh_off..sh_off + 4].copy_from_slice(&(raw_seg.len() as u32).to_le_bytes());
            seg_headers[sh_off + 4..sh_off + 8]
                .copy_from_slice(&(enc_seg.len() as u32).to_le_bytes());
            seg_hmacs[s_idx * 32..(s_idx + 1) * 32].copy_from_slice(&seg_hmac);
            seg_ciphertexts.extend_from_slice(&enc_seg);
        }

        let mut enc_headers = seg_headers;
        let mut ch_cipher = Aes256Ctr::new(&ch_enc_key.into(), &ch_iv.into());
        ch_cipher.apply_keystream(&mut enc_headers);

        let mut macs = Vec::with_capacity(32 + seg_hmacs.len());
        macs.extend_from_slice(&next_cluster_hmac);
        macs.extend_from_slice(&seg_hmacs);

        let ch_hmac = compute_aea_hmac(&ch_hmac_key, &[&macs], &enc_headers)?;
        next_cluster_hmac = ch_hmac;

        let mut blob = Vec::with_capacity(enc_headers.len() + macs.len() + seg_ciphertexts.len());
        blob.extend_from_slice(&enc_headers);
        blob.extend_from_slice(&macs);
        blob.extend_from_slice(&seg_ciphertexts);
        cluster_blobs[c_idx] = blob;
    }

    let cluster0_hmac = next_cluster_hmac;

    let mut root_plain = [0u8; 48];
    root_plain[0..8].copy_from_slice(&(raw_payload.len() as u64).to_le_bytes());
    root_plain[16..20].copy_from_slice(&(segment_size as u32).to_le_bytes());
    root_plain[20..24].copy_from_slice(&(segments_per_cluster as u32).to_le_bytes());
    root_plain[24] = compression_algorithm;
    root_plain[25] = 0;

    let (root_hmac_key, root_enc_key, root_iv) = derive_root_keys(&main_key)?;
    let mut root_enc = root_plain.to_vec();
    let mut root_cipher = Aes256Ctr::new(&root_enc_key.into(), &root_iv.into());
    root_cipher.apply_keystream(&mut root_enc);
    let root_hmac = compute_aea_hmac(&root_hmac_key, &[&cluster0_hmac, &auth_data], &root_enc)?;

    let mut out = Vec::new();
    out.extend_from_slice(AEA_MAGIC);
    out.extend_from_slice(&profile_id.to_le_bytes());
    out.extend_from_slice(&(auth_data.len() as u32).to_le_bytes());
    out.extend_from_slice(&auth_data);
    out.extend_from_slice(&salt);
    out.extend_from_slice(&root_hmac);
    out.extend_from_slice(&root_enc);
    out.extend_from_slice(&cluster0_hmac);
    for blob in cluster_blobs {
        out.extend_from_slice(&blob);
    }

    Ok(out)
}

/// Parse an AEA1 prologue directly from a `Read + Seek` stream at `base_offset`
/// without reading the entire multi-GiB container into memory.
pub fn parse_aea_prologue_from_reader<R: Read + Seek>(
    reader: &mut R,
    base_offset: u64,
) -> Result<AeaPrologue> {
    reader.seek(SeekFrom::Start(base_offset))?;
    let mut head = [0u8; 12];
    reader.read_exact(&mut head)?;
    if &head[0..4] != AEA_MAGIC {
        return Err(FwprepError::invalid("aea", "missing AEA1 magic"));
    }
    let profile_and_scrypt = u32::from_le_bytes(head[4..8].try_into().unwrap());
    let profile_id = profile_and_scrypt & 0x00FF_FFFF;
    let scrypt_strength = (profile_and_scrypt >> 24) as u8;
    let auth_data_len = u32::from_le_bytes(head[8..12].try_into().unwrap());

    let mut auth_data = vec![0u8; auth_data_len as usize];
    reader.read_exact(&mut auth_data)?;
    let auth_kv = parse_auth_data_kv(&auth_data);

    Ok(AeaPrologue {
        profile_id,
        scrypt_strength,
        auth_data_len,
        auth_data,
        auth_kv,
        header_end_offset: 12 + auth_data_len as usize,
    })
}

#[derive(Debug, Clone)]
struct IndexedSegment {
    raw_offset: u64,
    raw_size: u32,
    file_offset: u64,
    comp_size: u32,
    cluster_idx: u32,
    seg_idx: u32,
    hmac: [u8; 32],
}

/// Streaming random-access AEA1 Profile 1 reader with LRU segment cache.
///
/// Works directly over a `(base_offset, range_len)` slice of a `Read + Seek` stream
/// (such as a ZIP Stored `.dmg.aea` entry inside an IPSW), implementing both `BlockReader`
/// and `Read + Seek` so `DmgReader::open` can mount a 10+ GiB encrypted DMG with O(1) RAM.
pub struct AeaRandomReader<R: Read + Seek> {
    reader: R,
    pub prologue: AeaPrologue,
    pub root: AeaRootHeader,
    cluster_keys: Vec<[u8; 32]>,
    segments: Vec<IndexedSegment>,
    cache: VecDeque<(usize, Vec<u8>)>,
    cache_capacity: usize,
    cursor: u64,
}

impl<R: Read + Seek> AeaRandomReader<R> {
    pub fn open(reader: R, key_source: &AeaKeySource) -> Result<Self> {
        let mut r = reader;
        let len = r.seek(SeekFrom::End(0))?;
        Self::open_range(r, 0, len, key_source)
    }

    pub fn open_range(
        mut reader: R,
        base_offset: u64,
        range_len: u64,
        key_source: &AeaKeySource,
    ) -> Result<Self> {
        let range_end = base_offset
            .checked_add(range_len)
            .ok_or_else(|| FwprepError::invalid("aea", "range overflow"))?;
        let prologue = parse_aea_prologue_from_reader(&mut reader, base_offset)?;
        let sym_key = resolve_symmetric_key(&prologue, key_source)?;

        let mut pos = base_offset + prologue.header_end_offset as u64;
        if pos + 32 + 112 > range_end {
            return Err(FwprepError::invalid("aea", "truncated salt or root header"));
        }
        reader.seek(SeekFrom::Start(pos))?;
        let mut salt = [0u8; 32];
        reader.read_exact(&mut salt)?;
        let mut root_block = [0u8; 112];
        reader.read_exact(&mut root_block)?;
        pos += 32 + 112;

        let mut amk_info = Vec::with_capacity(11);
        amk_info.extend_from_slice(b"AEA_AMK");
        amk_info.extend_from_slice(&prologue.profile_id.to_le_bytes());
        let main_key_vec = hkdf_derive(&sym_key, &salt, &amk_info, 32)?;
        let mut main_key = [0u8; 32];
        main_key.copy_from_slice(&main_key_vec);

        let root_hmac_expected = &root_block[0..32];
        let root_enc = &root_block[32..80];
        let cluster0_hmac_expected = &root_block[80..112];

        let (root_hmac_key, root_enc_key, root_iv) = derive_root_keys(&main_key)?;
        let root_hmac_actual = compute_aea_hmac(
            &root_hmac_key,
            &[cluster0_hmac_expected, &prologue.auth_data],
            root_enc,
        )?;
        if root_hmac_actual.as_slice() != root_hmac_expected {
            return Err(FwprepError::integrity(
                "aea",
                "Root Header HMAC-SHA256 verification failed (wrong key or corrupted container)",
            ));
        }

        let mut root_plain = root_enc.to_vec();
        let mut cipher = Aes256Ctr::new(&root_enc_key.into(), &root_iv.into());
        cipher.apply_keystream(&mut root_plain);

        let root = AeaRootHeader {
            raw_size: u64::from_le_bytes(root_plain[0..8].try_into().unwrap()),
            container_size: u64::from_le_bytes(root_plain[8..16].try_into().unwrap()),
            segment_size: u32::from_le_bytes(root_plain[16..20].try_into().unwrap()),
            segments_per_cluster: u32::from_le_bytes(root_plain[20..24].try_into().unwrap()),
            compression_algorithm: root_plain[24],
            checksum_algorithm: root_plain[25],
        };

        if root.segments_per_cluster == 0 || root.segment_size == 0 {
            return Err(FwprepError::invalid(
                "aea",
                "invalid segment_size or segments_per_cluster == 0",
            ));
        }

        let checksum_size = segment_checksum_size(root.checksum_algorithm)?;
        let seg_hdr_stride = 8 + checksum_size;
        let spc = root.segments_per_cluster as usize;
        let seg_headers_len = spc * seg_hdr_stride;
        let macs_len = 32 + spc * 32;
        let cluster_hdr_total = seg_headers_len + macs_len;

        let mut expected_cluster_hmac = [0u8; 32];
        expected_cluster_hmac.copy_from_slice(cluster0_hmac_expected);

        let mut cluster_keys = Vec::new();
        let mut segments = Vec::new();
        let mut raw_cursor = 0u64;
        let mut cluster_idx = 0u32;
        let mut hdr_buf = vec![0u8; cluster_hdr_total];

        while raw_cursor < root.raw_size {
            if pos + cluster_hdr_total as u64 > range_end {
                return Err(FwprepError::invalid(
                    "aea",
                    format!("truncated cluster {cluster_idx} header"),
                ));
            }
            reader.seek(SeekFrom::Start(pos))?;
            reader.read_exact(&mut hdr_buf)?;
            pos += cluster_hdr_total as u64;

            let enc_headers = &hdr_buf[0..seg_headers_len];
            let macs = &hdr_buf[seg_headers_len..cluster_hdr_total];

            let cluster_key = derive_cluster_key(&main_key, cluster_idx)?;
            let (ch_hmac_key, ch_enc_key, ch_iv) = derive_cluster_header_keys(&cluster_key)?;
            let actual_ch_hmac = compute_aea_hmac(&ch_hmac_key, &[macs], enc_headers)?;
            if actual_ch_hmac != expected_cluster_hmac {
                return Err(FwprepError::integrity(
                    "aea",
                    format!("cluster {cluster_idx} header HMAC verification failed"),
                ));
            }

            let mut ch_plain = enc_headers.to_vec();
            let mut ch_cipher = Aes256Ctr::new(&ch_enc_key.into(), &ch_iv.into());
            ch_cipher.apply_keystream(&mut ch_plain);

            expected_cluster_hmac.copy_from_slice(&macs[0..32]);
            cluster_keys.push(cluster_key);

            for seg_idx in 0..spc {
                if raw_cursor >= root.raw_size {
                    break;
                }
                let sh_off = seg_idx * seg_hdr_stride;
                let seg_raw_size =
                    u32::from_le_bytes(ch_plain[sh_off..sh_off + 4].try_into().unwrap());
                let seg_comp_size =
                    u32::from_le_bytes(ch_plain[sh_off + 4..sh_off + 8].try_into().unwrap());
                if seg_raw_size == 0 && seg_comp_size == 0 {
                    break;
                }
                if pos + seg_comp_size as u64 > range_end {
                    return Err(FwprepError::invalid(
                        "aea",
                        format!("truncated segment {cluster_idx}:{seg_idx}"),
                    ));
                }
                let mut seg_hmac = [0u8; 32];
                let seg_hmac_off = 32 + seg_idx * 32;
                seg_hmac.copy_from_slice(&macs[seg_hmac_off..seg_hmac_off + 32]);

                segments.push(IndexedSegment {
                    raw_offset: raw_cursor,
                    raw_size: seg_raw_size,
                    file_offset: pos,
                    comp_size: seg_comp_size,
                    cluster_idx,
                    seg_idx: seg_idx as u32,
                    hmac: seg_hmac,
                });
                pos += seg_comp_size as u64;
                raw_cursor += seg_raw_size as u64;
            }

            cluster_idx += 1;
        }

        Ok(Self {
            reader,
            prologue,
            root,
            cluster_keys,
            segments,
            cache: VecDeque::with_capacity(32),
            cache_capacity: 32,
            cursor: 0,
        })
    }

    fn load_segment(&mut self, index: usize) -> Result<Vec<u8>> {
        if let Some(pos) = self.cache.iter().position(|(i, _)| *i == index) {
            let entry = self.cache.remove(pos).unwrap();
            let data = entry.1.clone();
            self.cache.push_front(entry);
            return Ok(data);
        }

        let seg = self.segments[index].clone();
        self.reader.seek(SeekFrom::Start(seg.file_offset))?;
        let mut seg_enc = vec![0u8; seg.comp_size as usize];
        self.reader.read_exact(&mut seg_enc)?;

        let cluster_key = &self.cluster_keys[seg.cluster_idx as usize];
        let (s_hmac_key, s_enc_key, s_iv) = derive_segment_keys(cluster_key, seg.seg_idx)?;
        let actual_hmac = compute_aea_hmac(&s_hmac_key, &[], &seg_enc)?;
        if actual_hmac != seg.hmac {
            return Err(FwprepError::integrity(
                "aea",
                format!(
                    "segment {}:{} HMAC verification failed",
                    seg.cluster_idx, seg.seg_idx
                ),
            ));
        }

        let mut seg_plain = seg_enc;
        let mut seg_cipher = Aes256Ctr::new(&s_enc_key.into(), &s_iv.into());
        seg_cipher.apply_keystream(&mut seg_plain);

        let decompressed = if seg.comp_size == seg.raw_size {
            seg_plain
        } else {
            decompress_segment(
                self.root.compression_algorithm,
                &seg_plain,
                seg.raw_size as usize,
            )?
        };

        if decompressed.len() != seg.raw_size as usize {
            return Err(FwprepError::invalid(
                "aea",
                format!(
                    "segment {}:{} size mismatch: expected {}, got {}",
                    seg.cluster_idx,
                    seg.seg_idx,
                    seg.raw_size,
                    decompressed.len()
                ),
            ));
        }

        if self.cache.len() >= self.cache_capacity {
            self.cache.pop_back();
        }
        self.cache.push_front((index, decompressed.clone()));
        Ok(decompressed)
    }
}

impl<R: Read + Seek> BlockReader for AeaRandomReader<R> {
    fn total_len(&self) -> u64 {
        self.root.raw_size
    }

    fn read_at(&mut self, offset: u64, buf: &mut [u8]) -> Result<()> {
        if offset.saturating_add(buf.len() as u64) > self.root.raw_size {
            return Err(FwprepError::invalid(
                "aea",
                format!(
                    "read out of bounds: {offset}..{} > {}",
                    offset + buf.len() as u64,
                    self.root.raw_size
                ),
            ));
        }
        let mut remaining = buf.len();
        let mut cur_off = offset;
        let mut dst = 0usize;

        while remaining > 0 {
            let idx = self
                .segments
                .binary_search_by(|s| {
                    if cur_off < s.raw_offset {
                        std::cmp::Ordering::Greater
                    } else if cur_off >= s.raw_offset + s.raw_size as u64 {
                        std::cmp::Ordering::Less
                    } else {
                        std::cmp::Ordering::Equal
                    }
                })
                .map_err(|_| FwprepError::invalid("aea", format!("unmapped offset {cur_off}")))?;

            let seg_raw_offset = self.segments[idx].raw_offset;
            let seg_raw_size = self.segments[idx].raw_size as u64;
            let in_seg = (cur_off - seg_raw_offset) as usize;
            let avail = (seg_raw_offset + seg_raw_size - cur_off) as usize;
            let to_copy = remaining.min(avail);

            let data = self.load_segment(idx)?;
            buf[dst..dst + to_copy].copy_from_slice(&data[in_seg..in_seg + to_copy]);

            cur_off += to_copy as u64;
            dst += to_copy;
            remaining -= to_copy;
        }
        Ok(())
    }
}

impl<R: Read + Seek> Read for AeaRandomReader<R> {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        if self.cursor >= self.root.raw_size || buf.is_empty() {
            return Ok(0);
        }
        let avail = (self.root.raw_size - self.cursor).min(buf.len() as u64) as usize;
        self.read_at(self.cursor, &mut buf[..avail])
            .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e.to_string()))?;
        self.cursor += avail as u64;
        Ok(avail)
    }
}

impl<R: Read + Seek> Seek for AeaRandomReader<R> {
    fn seek(&mut self, pos: SeekFrom) -> std::io::Result<u64> {
        let next = match pos {
            SeekFrom::Start(n) => n as i128,
            SeekFrom::End(d) => self.root.raw_size as i128 + d as i128,
            SeekFrom::Current(d) => self.cursor as i128 + d as i128,
        };
        if next < 0 {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "seek before start of AEA stream",
            ));
        }
        self.cursor = next as u64;
        Ok(self.cursor)
    }
}
