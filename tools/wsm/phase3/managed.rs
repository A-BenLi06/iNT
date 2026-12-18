// SPDX-License-Identifier: GPL-3.0-only
//! One explicitly configured desktop service per private WSM session.
use super::*;
use std::time::Instant;

// Assign the supervisor before it can create any workers. Windows then
// includes every child at creation, with no spawn/assignment race. The job
// handle itself is private to the supervisor and lasts until process exit.
fn own_process_tree() -> io::Result<()> {
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
    use std::sync::OnceLock;
    use windows_sys::Win32::System::{JobObjects::*, Threading::GetCurrentProcess};

    static JOB: OnceLock<OwnedHandle> = OnceLock::new();
    let raw = unsafe { CreateJobObjectW(std::ptr::null(), std::ptr::null()) };
    if raw.is_null() {
        return Err(io::Error::last_os_error());
    }
    let job = unsafe { OwnedHandle::from_raw_handle(raw) };
    let mut limits = JOBOBJECT_EXTENDED_LIMIT_INFORMATION::default();
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    unsafe {
        if SetInformationJobObject(
            job.as_raw_handle(), JobObjectExtendedLimitInformation,
            std::ptr::from_ref(&limits).cast(), std::mem::size_of_val(&limits) as u32,
        ) == 0 || AssignProcessToJobObject(job.as_raw_handle(), GetCurrentProcess()) == 0 {
            return Err(io::Error::last_os_error());
        }
    }
    JOB.set(job).expect("single managed supervisor per process");
    Ok(())
}

pub(super) fn serve() -> io::Result<()> {
    let mut args = env::args_os().skip(2);
    let name = args.next().and_then(|s| s.into_string().ok()).filter(|s| {
        !s.is_empty() && s.len() < 128 && s != "com.apple" && !s.starts_with("com.apple.")
            && s.bytes().all(|b| b.is_ascii_alphanumeric() || b".-_".contains(&b))
    }).ok_or_else(|| io::Error::other("expected an application service name"))?;
    if args.len() == 0 {
        return Err(io::Error::other("missing listener host arguments"));
    }
    // Only the trusted coordinator supplies arguments. No guest string
    // selects the Windows executable, guest binary or data directory.
    let host = env::current_exe()?.with_file_name("iuwp.exe");
    if !host.is_file() {
        return Err(io::Error::other("missing sibling iuwp.exe"));
    }
    own_process_tree()?;
    let kernel = Arc::new(Kernel::default());
    kernel.manage(name.clone());
    let client = listen_for(kernel.clone(), false)?;
    let service = listen_for(kernel.clone(), true)?;
    let mut command = Command::new(host);
    command.args(args).env(SESSION_ENV, service).env("IUWP_IPC_SERVICE", name)
        .env_remove("IUWP_KEEP_SERVICE").stdin(Stdio::null())
        .stdout(Stdio::from(io::stderr())).stderr(Stdio::inherit());

    // The listener endpoint is never returned to the coordinator's clients.
    writeln!(io::stdout(), "{client}")?;
    io::stdout().flush()?;
    let shutdown = kernel.clone();
    thread::Builder::new().spawn(move || {
        let _ = io::stdin().read(&mut [0]);
        shutdown.stop();
    })?;

    let mut failures = 0;
    let mut pending = None;
    let mut attempts = 0;
    while let Some(sequence) = kernel.wait_for_demand() {
        // A misconfigured worker may exit successfully without checking in.
        // Never respawn indefinitely for an unconsumed handshake.
        if pending != Some(sequence) {
            attempts = 0;
            pending = Some(sequence);
        }
        if attempts >= 3 {
            return Err(io::Error::other("service did not accept the queued message"));
        }
        attempts += 1;
        let start = Instant::now();
        let mut child = command.spawn()?;
        eprintln!("service-start pid={}", child.id());
        let status = loop {
            match child.try_wait() {
                Ok(Some(status)) => break status,
                Ok(None) if !kernel.stopped() => thread::sleep(Duration::from_millis(50)),
                result => {
                    let _ = child.kill();
                    child.wait()?;
                    result?;
                    return Ok(());
                }
            }
        };
        eprintln!("service-exit pid={} code={}", child.id(), status.code().unwrap_or(-1));
        if status.success() || start.elapsed() >= Duration::from_secs(10) {
            failures = 0;
        } else {
            failures += 1;
            if failures >= 3 {
                return Err(io::Error::other("service repeatedly failed during startup"));
            }
        }
    }
    Ok(())
}

#[cfg(test)]
#[test]
fn managed_endpoints_enforce_roles() {
    let kernel = Arc::new(Kernel::default());
    let name = "org.test.managed";
    kernel.manage(name.into());
    let connect = |service| {
        let endpoint = listen_for(kernel.clone(), service).unwrap();
        crate::ipc::Client::connect(Connection::connect(&endpoint).unwrap()).unwrap()
    };
    let mut client = connect(false);
    let mut server = connect(true);
    let port = client.allocate(1).unwrap();
    assert!(client.check_in(name).is_err());
    assert_ne!(client.publish(name, port), 0);
    assert!(client.lookup("org.test.managed.other").is_err());
    assert!(server.check_in("org.test.managed.other").is_err());
    let first = client.service_generation(false);
    assert_ne!(first, 0);
    assert_eq!(client.service_generation(true), 0);
    client.lookup(name).unwrap();
    assert_eq!(client.stats().unwrap().messages, 0);
    server.check_in(name).unwrap();
    assert_eq!(client.service_generation(true), first);
    assert!(server.check_in(name).is_err());
    drop(server);
    let deadline = Instant::now() + Duration::from_secs(5);
    while client.service_generation(false) == first {
        assert!(Instant::now() < deadline);
        thread::sleep(Duration::from_millis(5));
    }
    let next = client.service_generation(false);
    assert_ne!(next, 0);
    assert_eq!(client.service_generation(true), 0);
    let mut replacement = connect(true);
    let rx = replacement.check_in(name).unwrap();
    assert_eq!(client.service_generation(true), next);
    assert_eq!(replacement.destroy(rx), 0);
    assert_ne!(client.service_generation(false), next);
    assert_eq!(client.service_generation(true), 0);
    assert!(client.check_in(name).is_err());
    kernel.stop();
    assert_eq!(kernel.wait_for_demand(), None);
}
