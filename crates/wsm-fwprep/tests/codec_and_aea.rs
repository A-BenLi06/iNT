use std::collections::BTreeMap;

use base64::Engine as _;
use p256::SecretKey;
use p256::elliptic_curve::sec1::ToEncodedPoint;

use wsm_fwprep::aea::{
    AEA_COMP_LZFSE, AEA_COMP_LZVN, AEA_COMP_NONE, AEA_COMP_ZLIB, AeaKeySource,
    decrypt_aea_to_writer, encrypt_aea_profile1, hpke_p256_seal_base, parse_aea_key_str,
};
use wsm_fwprep::codec::lzfse::{
    decompress_lzfse, decompress_lzvn, encode_lzfse_lzvn, encode_lzfse_uncompressed,
};

#[test]
fn lzfse_and_lzvn_roundtrip() {
    let payload = b"WSM Apple Silicon firmware prep test payload! ".repeat(64);

    // 1. bvx- uncompressed block
    let enc_raw = encode_lzfse_uncompressed(&payload);
    let dec_raw = decompress_lzfse(&enc_raw).expect("decompress bvx-");
    assert_eq!(dec_raw, payload);

    // 2. bvxn LZVN block
    let enc_lzvn = encode_lzfse_lzvn(&payload);
    let dec_lzvn = decompress_lzfse(&enc_lzvn).expect("decompress bvxn");
    assert_eq!(dec_lzvn, payload);

    // 3. Raw LZVN with back-reference match opcode:
    // Small literal 4 bytes "ABCD" (0xE4), then small-D match: L=0, M=4 (m-3=1 -> 0x08), D=4 (0x00, 0x04), then EOS (0x06)
    let lzvn_stream = vec![0xE4, b'A', b'B', b'C', b'D', 0x08, 0x04, 0x06];
    let dec_match = decompress_lzvn(&lzvn_stream, Some(8)).expect("decompress lzvn match");
    assert_eq!(dec_match, b"ABCDABCD");
}

#[test]
fn aea_symmetric_and_hpke_fcs_roundtrip_and_tamper_detection() {
    let sym_key: [u8; 32] = [0x42; 32];
    let payload = b"Cryptex1,SystemOS inner DMG test stream! ".repeat(120);

    // Test hex & base64 key parsing
    let hex_str = "42".repeat(32);
    assert_eq!(parse_aea_key_str(&hex_str).unwrap(), sym_key);
    let b64_str = base64::engine::general_purpose::STANDARD.encode(sym_key);
    assert_eq!(parse_aea_key_str(&b64_str).unwrap(), sym_key);

    // Prepare P-256 recipient & ephemeral keys for HPKE com.apple.wkms.fcs-response
    let recipient_priv: [u8; 32] = [0x11; 32];
    let recipient_sk = SecretKey::from_slice(&recipient_priv).unwrap();
    let recipient_pub = recipient_sk
        .public_key()
        .to_encoded_point(false)
        .as_bytes()
        .to_vec();
    let ephemeral_priv: [u8; 32] = [0x22; 32];

    let (enc_pub, wrapped_key) =
        hpke_p256_seal_base(&recipient_pub, &ephemeral_priv, b"", b"", &sym_key).unwrap();
    let fcs_json = serde_json::json!({
        "enc-request": base64::engine::general_purpose::STANDARD.encode(&enc_pub),
        "wrapped-key": base64::engine::general_purpose::STANDARD.encode(&wrapped_key),
    });
    let mut auth_kv = BTreeMap::new();
    auth_kv.insert(
        "com.apple.wkms.fcs-response".to_string(),
        serde_json::to_vec(&fcs_json).unwrap(),
    );

    for algo in [AEA_COMP_NONE, AEA_COMP_LZFSE, AEA_COMP_LZVN, AEA_COMP_ZLIB] {
        let aea_bytes = encrypt_aea_profile1(&payload, &sym_key, &auth_kv, algo, 1024, 2).unwrap();

        // 1. Decrypt with direct symmetric key
        let mut out_sym = Vec::new();
        let hdr = decrypt_aea_to_writer(
            &aea_bytes,
            &AeaKeySource::SymmetricKey(sym_key),
            &mut out_sym,
        )
        .expect("decrypt AEA with symmetric key");
        assert_eq!(hdr.raw_size as usize, payload.len());
        assert_eq!(out_sym, payload);

        // 2. Decrypt via HPKE P-256 FCS key unwrapping
        let mut out_hpke = Vec::new();
        decrypt_aea_to_writer(
            &aea_bytes,
            &AeaKeySource::FcsPrivateKey(recipient_priv),
            &mut out_hpke,
        )
        .expect("decrypt AEA via HPKE FCS");
        assert_eq!(out_hpke, payload);

        // 3. Tamper detection: flip last byte of ciphertext -> must fail HMAC
        let mut tampered = aea_bytes.clone();
        let last = tampered.len() - 1;
        tampered[last] ^= 0xFF;
        let mut dummy = Vec::new();
        assert!(
            decrypt_aea_to_writer(&tampered, &AeaKeySource::SymmetricKey(sym_key), &mut dummy)
                .is_err(),
            "tampered AEA container must fail HMAC check"
        );
    }
}
