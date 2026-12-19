use std::{fs, io::Write};

use serde_json::json;
use sha2::{Digest, Sha384};
use wsm_fwprep::{
    manifest::verify_prepared_dir,
    registry::build_im4p_der,
    trust_cache::{FILENAME, add_to_runtime, validate_payload},
};
use zip::{ZipWriter, write::SimpleFileOptions};

fn payload() -> Vec<u8> {
    let mut bytes = vec![0; 72];
    bytes[0] = 2;
    bytes[20] = 2;
    bytes[24] = 1;
    bytes[48] = 2;
    bytes
}

#[test]
fn v2_requires_complete_ordered_entries() {
    let mut bytes = payload();
    assert_eq!(validate_payload(&bytes).unwrap(), 2);
    for len in 0..bytes.len() {
        assert!(validate_payload(&bytes[..len]).is_err());
    }
    for (offset, new) in [(0, 1), (20, 0), (23, 255), (48, 1), (48, 0)] {
        let mut bad = bytes.clone();
        bad[offset] = new;
        assert!(validate_payload(&bad).is_err());
    }
    bytes.push(0);
    assert!(validate_payload(&bytes).is_err());
}

#[test]
fn upgrade_checks_selected_identity_and_digest_before_writing() {
    let dir = tempfile::tempdir().unwrap();
    let dir = dir.path();
    let ipsw = dir.join("test.ipsw");
    let manifest = dir.join("manifest.json");
    let cache = dir.join(FILENAME);
    let good = build_im4p_der("trst", "1", &payload());
    let pack = |im4p: &[u8], digest: &[u8]| {
        let mut zip = ZipWriter::new(fs::File::create(&ipsw).unwrap());
        let identity = |board: &str, path: &str| {
            plist::plist!({
                "Info": {"DeviceClass": board},
                "Manifest": {
                    "OS": {"Info": {"Path": "os"}},
                    "StaticTrustCache": {
                        "Info": {"Path": path},
                        "Digest": plist::Value::Data(digest.into()),
                    },
                },
            })
        };
        let build = plist::plist!({
            "ProductVersion": "27.3",
            "ProductBuildVersion": "26C62",
            "BuildIdentities": [
                identity("other", "missing.trustcache"),
                identity("j313ap", "selected.trustcache"),
            ],
        });
        zip.start_file("BuildManifest.plist", SimpleFileOptions::default())
            .unwrap();
        plist::to_writer_xml(&mut zip, &build).unwrap();
        zip.start_file("selected.trustcache", SimpleFileOptions::default())
            .unwrap();
        zip.write_all(im4p).unwrap();
        zip.finish().unwrap();
    };
    let meta = json!({
        "schema_version": 1,
        "product_version": "27.3",
        "product_build_version": "26C62",
        "device_class": "j313ap",
        "data_initialized": false,
        "newer_field": "preserve me",
    });
    pack(&good, &Sha384::digest(&good));
    for key in ["device_class", "product_version", "product_build_version"] {
        let mut wrong = meta.clone();
        wrong[key] = "wrong".into();
        fs::write(&manifest, wrong.to_string()).unwrap();
        assert!(add_to_runtime(&ipsw, dir).is_err());
        assert!(!cache.exists());
        assert_eq!(fs::read_to_string(&manifest).unwrap(), wrong.to_string());
    }
    fs::write(&manifest, meta.to_string()).unwrap();
    assert_eq!(
        verify_prepared_dir(dir)
            .unwrap()
            .verified_trust_cache_entries,
        0
    );
    assert_eq!(add_to_runtime(&ipsw, dir).unwrap(), 2);
    let original = fs::read(&manifest).unwrap();
    let mut updated: serde_json::Value = serde_json::from_slice(&original).unwrap();
    updated
        .as_object_mut()
        .unwrap()
        .remove("static_trust_cache_sha256");
    assert_eq!(updated, meta);
    assert_eq!(
        verify_prepared_dir(dir)
            .unwrap()
            .verified_trust_cache_entries,
        2
    );
    let wrong = build_im4p_der("dtre", "1", &payload());
    for (im4p, digest) in [
        (&good, vec![0; 48]),
        (&good, vec![0; 32]),
        (&wrong, Sha384::digest(&wrong).to_vec()),
    ] {
        pack(im4p, &digest);
        assert!(add_to_runtime(&ipsw, dir).is_err());
        assert_eq!(fs::read(&cache).unwrap(), payload());
        assert_eq!(fs::read(&manifest).unwrap(), original);
    }
}
