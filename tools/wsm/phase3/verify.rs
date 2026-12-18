// SPDX-License-Identifier: GPL-3.0-only
use iuwp_phase3::{ipc::Client, session::Session};
use std::process::{Child, Command};
use std::time::{Duration, Instant};
use windows_sys::Win32::Foundation::CloseHandle;
use windows_sys::Win32::System::Threading::{
    GetProcessHandleCount, OpenProcess, PROCESS_QUERY_INFORMATION,
};

struct Worker(Child);
impl Drop for Worker {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

// As in WSM tests/phase3_ipc.rs, track kernel handles as well as IPC counters.
fn handles(pid: u32) -> u32 {
    unsafe {
        let process = OpenProcess(PROCESS_QUERY_INFORMATION, 0, pid);
        assert!(!process.is_null());
        let mut count = 0;
        let ok = GetProcessHandleCount(process, &mut count);
        CloseHandle(process);
        assert_ne!(ok, 0);
        count
    }
}

fn until(label: &str, mut ready: impl FnMut() -> bool) {
    let start = Instant::now();
    while !ready() {
        assert!(start.elapsed() < Duration::from_secs(10), "{label} timeout");
        std::thread::sleep(Duration::from_millis(3));
    }
}

fn expect(worker: &mut Worker, code: i32) {
    until("worker", || {
        let Some(status) = worker.0.try_wait().unwrap() else { return false };
        assert_eq!(status.code(), Some(code), "{status}");
        true
    });
}

fn main() {
    let session = Session::start("./phase3-sessiond.exe").unwrap();
    let mut observer = Client::connect(session.connect().unwrap()).unwrap();
    let baseline = observer.stats().unwrap();
    let run = |host, role| Worker(session.configure(&mut Command::new(host))
        .env("IUWP_IPC_SERVICE", "org.iuwp.echo").arg("echo-arm64").arg(role).spawn().unwrap());
    for (server, client) in [("./uc.exe", "./probe.exe"), ("./probe.exe", "./uc.exe")] {
        let mut listener = run(server, "server");
        until("check-in", || observer.stats().unwrap().ports > baseline.ports);
        let mut caller = run(client, "client");
        expect(&mut listener, 77);
        expect(&mut caller, 78);
        until("normal cleanup", || observer.stats().unwrap() == baseline);
        println!("{client} -> {server}: reply, send-once exhaustion, 16 MiB OOL and cleanup passed");

        let before = handles(session.id());
        let mut listener = run(server, "s!");
        until("second check-in", || observer.stats().unwrap().ports > baseline.ports);
        let mut caller = run(client, "c!");
        until("orphan message", || {
            assert!(listener.0.try_wait().unwrap().is_none());
            assert!(caller.0.try_wait().unwrap().is_none());
            let stats = observer.stats().unwrap();
            stats.messages > baseline.messages && stats.mappings == baseline.mappings + 1
        });
        listener.0.kill().unwrap();
        assert!(!listener.0.wait().unwrap().success());
        expect(&mut caller, 79);
        until("forced exit cleanup", || {
            observer.stats().unwrap() == baseline && handles(session.id()) <= before
        });
        println!("{client} -> {server}: forced exit, port-set dead name, queue, mapping and handle cleanup passed");
    }
}
