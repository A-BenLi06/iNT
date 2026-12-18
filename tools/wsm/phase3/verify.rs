// SPDX-License-Identifier: GPL-3.0-only
use iuwp_phase3::{ipc::Client, session::Session};
use std::{process::{Child, Command}, time::{Duration, Instant}};

struct Worker(Child);
impl Drop for Worker {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn main() {
    let session = Session::start("./phase3-sessiond.exe").unwrap();
    let mut observer = Client::connect(session.connect().unwrap()).unwrap();
    let baseline = observer.stats().unwrap();
    for (server, client) in [("./uc.exe", "./probe.exe"), ("./probe.exe", "./uc.exe")] {
        let run = |host, role| Worker(session.configure(&mut Command::new(host))
            .env("IUWP_IPC_SERVICE", "org.iuwp.echo").arg("echo-arm64").arg(role).spawn().unwrap());
        let start = Instant::now();
        let listener = run(server, "server");
        while observer.stats().unwrap().ports == baseline.ports {
            assert!(start.elapsed().as_secs() < 5, "listener startup timeout");
            std::thread::sleep(Duration::from_millis(2));
        }
        let mut actors = [listener, run(client, "client")];
        for (actor, expected) in actors.iter_mut().zip([77, 78]) {
            loop {
                if let Some(status) = actor.0.try_wait().unwrap() {
                    assert_eq!(status.code(), Some(expected), "{status}");
                    break;
                }
                assert!(start.elapsed().as_secs() < 15, "worker timeout");
                std::thread::sleep(Duration::from_millis(10));
            }
        }
        while observer.stats().unwrap() != baseline {
            assert!(start.elapsed().as_secs() < 17, "session resources not released");
            std::thread::sleep(Duration::from_millis(10));
        }
        println!("{client} -> {server}: reply, send-once exhaustion, 16 MiB OOL and cleanup passed");
    }
}
