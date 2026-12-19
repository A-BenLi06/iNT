//! The session owner must also reap workers that never return to Mach IPC.
#![cfg(all(windows, target_arch = "x86_64"))]

use std::env;
use std::fs;
use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
use std::process::Command;
use std::thread;
use std::time::{Duration, Instant};
use windows_sys::Win32::Foundation::{WAIT_OBJECT_0, WAIT_TIMEOUT};
use windows_sys::Win32::System::Threading::{
    OpenProcess, PROCESS_SYNCHRONIZE, WaitForSingleObject,
};
use wsm::session::{Session, launch_worker};

fn peer(role: &str) -> Command {
    let mut command = Command::new(env::current_exe().unwrap());
    command
        .args(["--exact", "session_reaps_descendants"])
        .env("WSM_TEST_ROLE", role);
    command
}

#[test]
fn session_reaps_descendants() {
    match env::var("WSM_TEST_ROLE").as_deref() {
        Ok("child") => {
            assert_eq!(launch_worker().unwrap(), None);
            let mut descendant = peer("grandchild").spawn().unwrap();
            fs::write(
                env::var_os("WSM_TEST_PID").unwrap(),
                descendant.id().to_le_bytes(),
            )
            .unwrap();
            descendant.wait().unwrap();
            return;
        }
        Ok("grandchild") => return thread::sleep(Duration::from_secs(30)),
        _ => {}
    }

    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let temp = tempfile::tempdir().unwrap();
    let path = temp.path().join("pid");
    let mut worker = session
        .configure(&mut peer("child"))
        .env("WSM_TEST_PID", &path)
        .spawn()
        .unwrap();
    let deadline = Instant::now() + Duration::from_secs(10);
    let pid = loop {
        assert!(worker.try_wait().unwrap().is_none());
        if let Ok(bytes) = fs::read(&path)
            && let Ok(id) = bytes.try_into()
        {
            break u32::from_le_bytes(id);
        }
        assert!(
            Instant::now() < deadline,
            "worker failed to start descendant"
        );
        thread::sleep(Duration::from_millis(10));
    };
    let raw = unsafe { OpenProcess(PROCESS_SYNCHRONIZE, 0, pid) };
    assert!(!raw.is_null());
    let descendant = unsafe { OwnedHandle::from_raw_handle(raw) };
    assert_eq!(
        unsafe { WaitForSingleObject(descendant.as_raw_handle(), 0) },
        WAIT_TIMEOUT
    );
    drop(session);
    for handle in [descendant.as_raw_handle(), worker.as_raw_handle()] {
        assert_eq!(unsafe { WaitForSingleObject(handle, 5000) }, WAIT_OBJECT_0);
    }
    worker.wait().unwrap();
}
