//! Opt-in boot and XPC check with the user's prepared Apple firmware.
#![cfg(all(windows, target_arch = "x86_64"))]

use std::collections::{BTreeMap, BTreeSet};
use std::io::{BufRead, BufReader, Read, Seek};
use std::path::Path;
use std::process::{Command, Stdio};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};
use wsm::ipc::Client;
use wsm::session::Session;

const SERVICES: [&str; 3] = ["notifyd", "configd", "opendirectoryd"];

#[test]
#[ignore = "boots local wsm-fwprep output (WSM_RUNTIME_DIR or runtime-out)"]
fn launchd_boot_and_xpc_lookup() {
    let dir = std::env::var_os("WSM_RUNTIME_DIR").unwrap_or_else(|| "runtime-out".into());
    let runtime = Path::new(&dir);
    assert!(
        runtime.join("manifest.json").is_file(),
        "missing prepared runtime at {runtime:?}"
    );

    // The session's Windows job owns PID 1 and all descendants, including
    // when a timeout or assertion unwinds this test.
    let session = Session::start(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let mut console = tempfile::tempfile().unwrap();
    let worker = |args: &[&str]| {
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_wsm"));
        session
            .configure(&mut cmd)
            .args(["run", "--runtime"])
            .arg(runtime)
            .args(args)
            .stdin(Stdio::null())
            .stdout(Stdio::null());
        cmd
    };
    let mut init = worker(&["--trace-exec", "/sbin/launchd"])
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    // Keep draining stderr throughout the query, even when verbose tracing
    // would fill a pipe. Only retain successful image changes.
    let trace = init.stderr.take().unwrap();
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        for line in BufReader::new(trace).split(b'\n').map_while(Result::ok) {
            let text = String::from_utf8_lossy(&line);
            if text.contains("error:") {
                eprintln!("{text}");
            }
            if let Some((_, msg)) = text
                .split_once("[wsm] exec pid=")
                .or_else(|| text.split_once("[wsm] spawn pid="))
                && let Some((pid, path)) = msg.split_once(" path=")
                && let Ok(pid) = pid.parse::<u32>()
                && let Some(name) = path.trim().rsplit('/').next()
                && (SERVICES.contains(&name) || path.trim() == "/usr/libexec/xpcproxy")
            {
                let _ = tx.send((name.to_owned(), pid));
            }
        }
    });
    let deadline = Instant::now() + Duration::from_secs(300);
    let mut services = BTreeMap::new();
    let mut proxies = BTreeSet::new();
    while services.len() < SERVICES.len() || !services.values().all(|pid| proxies.contains(pid)) {
        assert!(
            init.try_wait().unwrap().is_none(),
            "launchd exited with {services:?}"
        );
        assert!(
            Instant::now() < deadline,
            "boot timed out with {services:?}"
        );
        match rx.recv_timeout(Duration::from_millis(250)) {
            Ok((name, pid)) if name == "xpcproxy" => {
                proxies.insert(pid);
            }
            Ok((name, pid)) => {
                eprintln!("{name} executed as guest PID {pid}");
                services.entry(name).or_insert(pid);
            }
            Err(mpsc::RecvTimeoutError::Timeout) => (),
            Err(mpsc::RecvTimeoutError::Disconnected) => {
                panic!("launchd trace closed with {services:?}")
            }
        }
    }

    // A fresh guest performs the bootstrap lookup and changes notifyd state.
    let key = "org.wsm.phase4";
    let expected = "4198461";
    // Keep the registration alive until the post. When the last token is
    // cancelled, notifyd can discard all state associated with the name.
    let mut query = worker(&[
        "/usr/bin/notifyutil",
        "-1",
        key,
        "-s",
        key,
        expected,
        "-g",
        key,
        "-p",
        key,
    ])
    .stdout(console.try_clone().unwrap())
    .spawn()
    .unwrap();
    let deadline = Instant::now() + Duration::from_secs(30);
    let status = loop {
        if let Some(status) = query.try_wait().unwrap() {
            break status;
        }
        assert!(
            init.try_wait().unwrap().is_none(),
            "launchd exited during lookup"
        );
        assert!(Instant::now() < deadline, "notifyutil timed out");
        thread::sleep(Duration::from_millis(25));
    };
    console.rewind().unwrap();
    let mut reply = String::new();
    console.take(1 << 20).read_to_string(&mut reply).unwrap();
    eprintln!("notifyutil returned {status} with {reply:?}");
    assert!(
        status.success()
            && reply
                .lines()
                .any(|line| line == format!("{key} {expected}"))
            && reply.lines().any(|line| line == key)
    );
    thread::sleep(Duration::from_secs(25));
    let mut observer = Client::connect(session.connect().unwrap()).unwrap();
    assert!(init.try_wait().unwrap().is_none() && observer.process_alive(1));
    for (name, pid) in services {
        assert!(observer.process_alive(pid), "{name} PID {pid} exited");
    }
}
