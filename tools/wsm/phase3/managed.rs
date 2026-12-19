// SPDX-License-Identifier: GPL-3.0-only
//! Explicitly configured desktop services in a shared WSM session.
use super::*;
use std::collections::{BTreeMap, BTreeSet};
use std::io::BufRead;
use std::time::Instant;

const MAX_SERVICES: usize = 16;
const MAX_CLIENTS: usize = 32;
const MAX_CATALOG_BYTES: u64 = 256 << 10;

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
    let name = args.next().and_then(|s| s.into_string().ok())
        .filter(|s| valid_name(s)).ok_or_else(|| io::Error::other("expected an application service name"))?;
    if args.len() == 0 {
        return Err(io::Error::other("missing listener host arguments"));
    }
    let host = prepare_host()?;
    let kernel = Arc::new(Kernel::default());
    kernel.manage(name.clone());
    let client = listen_for(kernel.clone(), Access::Client(vec![name.clone()].into()))?;
    let service = listener_command(&kernel, &host, &name, args)?;
    writeln!(io::stdout(), "{client}")?;
    io::stdout().flush()?;
    stop_on_stdin(&kernel)?;
    supervise(&kernel, &name, service, true)
}

fn valid_name(name: &str) -> bool {
    !name.is_empty() && name.len() < 128 && name != "com.apple" && !name.starts_with("com.apple.")
        && name.bytes().all(|b| b.is_ascii_alphanumeric() || b".-_".contains(&b))
}

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Catalog {
    services: Vec<ConfiguredService>,
    clients: Vec<ConfiguredClient>,
}

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct ConfiguredService {
    name: String,
    arguments: Vec<String>,
}

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct ConfiguredClient {
    id: String,
    services: Vec<String>,
}

struct ManagedGrant {
    credential: Arc<ClientGrant>,
    services: Vec<String>,
}

impl Catalog {
    fn read(path: &OsStr) -> io::Result<Self> {
        let mut bytes = Vec::new();
        std::fs::File::open(path)?.take(MAX_CATALOG_BYTES + 1).read_to_end(&mut bytes)?;
        if bytes.len() as u64 > MAX_CATALOG_BYTES {
            return Err(io::Error::other("oversized service catalog"));
        }
        let catalog: Self = serde_json::from_slice(&bytes)?;
        let names: BTreeSet<_> = catalog.services.iter().map(|service| &service.name).collect();
        if names.len() != catalog.services.len() || !(1..=MAX_SERVICES).contains(&names.len()) ||
            catalog.services.iter().any(|service| !valid_name(&service.name) || service.arguments.is_empty())
        {
            return Err(io::Error::other("invalid or duplicate managed service"));
        }
        let ids: BTreeSet<_> = catalog.clients.iter().map(|client| &client.id).collect();
        if ids.len() != catalog.clients.len() || !(1..=MAX_CLIENTS).contains(&ids.len()) ||
            catalog.clients.iter().any(|client| {
                let selected: BTreeSet<_> = client.services.iter().collect();
                !valid_name(&client.id) || selected.len() != client.services.len() ||
                    !selected.is_subset(&names)
            })
        {
            return Err(io::Error::other("invalid or duplicate client grant"));
        }
        Ok(catalog)
    }
}

pub(super) fn serve_catalog() -> io::Result<()> {
    let mut args = env::args_os().skip(2);
    let path = args.next().ok_or_else(|| io::Error::other("missing service catalog path"))?;
    if args.next().is_some() {
        return Err(io::Error::other("expected one service catalog path"));
    }
    let catalog = Catalog::read(&path)?;
    let host = prepare_host()?;
    let kernel = Arc::new(Kernel::default());
    let mut listeners = Vec::new();
    for service in catalog.services {
        kernel.manage(service.name.clone());
        let command = listener_command(&kernel, &host, &service.name, service.arguments)?;
        listeners.push((service.name, command));
    }
    let mut endpoints = BTreeMap::new();
    let mut grants = BTreeMap::new();
    for client in catalog.clients {
        let credential = Arc::new(ClientGrant::default());
        let access = Access::Client(client.services.clone().into());
        let endpoint = listen_with_grant(kernel.clone(), access, Some(credential.clone()))?;
        grants.insert(client.id.clone(), ManagedGrant { credential, services: client.services });
        endpoints.insert(client.id, endpoint);
    }
    let mut workers = Vec::new();
    for (name, command) in listeners {
        let kernel = kernel.clone();
        workers.push(thread::Builder::new().spawn(move || {
            if let Err(error) = supervise(&kernel, &name, command, false) {
                kernel.retire_service(&name);
                eprintln!("service-disabled name={name}: {error}");
            }
        })?);
    }
    // Only the trusted coordinator reads this startup pipe. Listener
    // credentials stay in the children created by the supervisor.
    writeln!(io::stdout(), "{}", serde_json::to_string(&endpoints)?)?;
    io::stdout().flush()?;
    catalog_control(&kernel, grants)?;
    for worker in workers {
        worker.join().map_err(|_| io::Error::other("managed supervisor panicked"))?;
    }
    Ok(())
}

fn prepare_host() -> io::Result<std::path::PathBuf> {
    // Catalog entries are supplied by the trusted coordinator, never guests.
    let host = env::current_exe()?.with_file_name("iuwp.exe");
    if !host.is_file() {
        return Err(io::Error::other("missing sibling iuwp.exe"));
    }
    own_process_tree()?;
    Ok(host)
}

fn listener_command(
    kernel: &Arc<Kernel>, host: &std::path::Path, name: &str,
    args: impl IntoIterator<Item = impl AsRef<OsStr>>,
) -> io::Result<Command> {
    let endpoint = listen_for(kernel.clone(), Access::Listener(name.into()))?;
    let mut command = Command::new(host);
    command.args(args).env(SESSION_ENV, endpoint).env("IUWP_IPC_SERVICE", name)
        .env_remove("IUWP_IPC_SERVICES").env_remove("IUWP_KEEP_SERVICE").stdin(Stdio::null())
        .stdout(Stdio::from(io::stderr())).stderr(Stdio::inherit());
    Ok(command)
}

fn stop_on_stdin(kernel: &Arc<Kernel>) -> io::Result<()> {
    let shutdown = kernel.clone();
    thread::Builder::new().spawn(move || {
        let _ = io::stdin().read(&mut [0]);
        shutdown.stop();
    })?;
    Ok(())
}

fn revoke_catalog_client(kernel: &Kernel, grants: &mut BTreeMap<String, ManagedGrant>, id: &str) -> bool {
    let Some(grant) = grants.get_mut(id) else { return false; };
    grant.credential.revoke(kernel);
    for service in std::mem::take(&mut grant.services) {
        if !grants.values().any(|other| other.services.contains(&service)) {
            // A revoked app may keep running. Release the service without
            // waiting for that app or the rest of the catalog to close.
            kernel.retire_service(&service);
        }
    }
    true
}

// Only the trusted coordinator owns this pipe. EOF or an invalid command
// shuts down the catalog. Retiring a name also invalidates existing rights.
fn catalog_control(kernel: &Arc<Kernel>, mut grants: BTreeMap<String, ManagedGrant>) -> io::Result<()> {
    let kernel = kernel.clone();
    thread::Builder::new().spawn(move || {
        let stdin = io::stdin();
        let mut input = stdin.lock();
        let mut line = Vec::new();
        loop {
            line.clear();
            // "retire " or "revoke " + up to 127 ASCII bytes + newline.
            if input.by_ref().take(135).read_until(b'\n', &mut line).is_err() { break; }
            let Some((command, name)) = line.strip_suffix(b"\n").and_then(|line| std::str::from_utf8(line).ok())
                .and_then(|line| line.split_once(' ')).filter(|(_, name)| valid_name(name))
                else { break; };
            match command {
                "retire" if kernel.retire_service(name) => (),
                "revoke" if revoke_catalog_client(&kernel, &mut grants, name) => {
                    eprintln!("catalog-client-revoked id={name}");
                }
                _ => break,
            }
        }
        for grant in grants.values() { grant.credential.revoke(&kernel); }
        kernel.stop();
    })?;
    Ok(())
}

fn supervise(kernel: &Kernel, name: &str, mut command: Command, legacy: bool) -> io::Result<()> {
    let mut failures = 0;
    let mut pending = None;
    let mut attempts = 0;
    while let Some(sequence) = kernel.wait_for_demand(name) {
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
        // Assemble the record before writing. Guest traces from the other
        // worker processes can share the redirected stderr handle.
        let started = if legacy {
            format!("service-start pid={}\n", child.id())
        } else {
            format!("service-start pid={} name={name}\n", child.id())
        };
        let _ = io::stderr().lock().write_all(started.as_bytes());
        let status = loop {
            match child.try_wait() {
                Ok(Some(status)) => break status,
                Ok(None) if kernel.active_service(name) => thread::sleep(Duration::from_millis(50)),
                result => {
                    let _ = child.kill();
                    let status = child.wait()?;
                    result?;
                    break status;
                }
            }
        };
        let exited = format!("service-exit pid={} code={}\n", child.id(), status.code().unwrap_or(-1));
        let _ = io::stderr().lock().write_all(exited.as_bytes());
        if !kernel.active_service(name) { break; }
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
        let access = if service {
            Access::Listener(name.into())
        } else {
            Access::Client(vec![name.into()].into())
        };
        let endpoint = listen_for(kernel.clone(), access).unwrap();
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
    assert_eq!(kernel.wait_for_demand(name), None);
}

#[cfg(test)]
#[test]
fn managed_catalog_keeps_grants_and_generations_separate() {
    use crate::ipc::Client;

    let kernel = Arc::new(Kernel::default());
    let alpha = "org.test.catalog.alpha";
    let beta = "org.test.catalog.beta";
    for name in [alpha, beta] {
        kernel.manage(name.into());
    }
    let connect = |access| {
        let endpoint = listen_for(kernel.clone(), access).unwrap();
        Client::connect(Connection::connect(&endpoint).unwrap()).unwrap()
    };
    let mut a = connect(Access::Listener(alpha.into()));
    let mut b = connect(Access::Listener(beta.into()));
    let mut both = connect(Access::Client(vec![alpha.into(), beta.into()].into()));
    let mut only_a = connect(Access::Client(vec![alpha.into()].into()));
    assert!(a.check_in(beta).is_err());
    assert!(b.check_in(alpha).is_err());
    assert!(only_a.lookup(beta).is_err());
    assert!(both.check_in(beta).is_err());
    let alpha_send = both.lookup(alpha).unwrap();
    let beta_send = both.lookup(beta).unwrap();
    assert_ne!(alpha_send, beta_send);
    let alpha_recv = a.check_in(alpha).unwrap();
    b.check_in(beta).unwrap();
    let generation = only_a.service_generation(true);
    assert_ne!(generation, 0);
    kernel.retire_service(beta);
    assert!(both.lookup(beta).is_err());
    assert!(b.check_in(beta).is_err());
    assert_eq!(only_a.service_generation(true), generation);
    assert_eq!(a.destroy(alpha_recv), 0);
    assert_ne!(only_a.service_generation(false), generation);
}

#[cfg(test)]
#[test]
fn managed_catalog_revokes_one_client_of_same_service() {
    use crate::{BUF, ipc::Client, staging};

    let kernel = Arc::new(Kernel::default());
    let name = "org.test.catalog.shared";
    let unrelated = "org.test.catalog.unrelated";
    kernel.manage(name.into());
    kernel.manage(unrelated.into());
    let access = || Access::Client(vec![name.into()].into());
    let mut grants = BTreeMap::new();
    let mut new_grant = |id: &str, service: &str| {
        let credential = Arc::new(ClientGrant::default());
        grants.insert(id.into(), ManagedGrant { credential: credential.clone(), services: vec![service.into()] });
        credential
    };
    let endpoint = listen_with_grant(kernel.clone(), access(), Some(new_grant("first", name))).unwrap();
    let second_endpoint = listen_with_grant(kernel.clone(), access(), Some(new_grant("second", name))).unwrap();
    let unrelated_endpoint = listen_with_grant(kernel.clone(), Access::Client(vec![unrelated.into()].into()),
                                               Some(new_grant("other", unrelated))).unwrap();
    let connect = |address: &str| Client::connect(Connection::connect(address).unwrap()).unwrap();
    let mut first = connect(&endpoint);
    let mut second = connect(&second_endpoint);
    let mut other = connect(&unrelated_endpoint);
    let mut outsider = connect(&listen_for(kernel.clone(), Access::Client(vec![].into())).unwrap());
    assert!(outsider.lookup(name).is_err());
    let mut worker = connect(&listen_for(kernel.clone(), Access::Listener(name.into())).unwrap());
    let receive = worker.check_in(name).unwrap();
    let mut vm = staging().unwrap();
    for client in [&mut first, &mut second] {
        let send = client.lookup(name).unwrap();
        for (i, word) in [19u32, 24, send, 0, 0, client.pid()].into_iter().enumerate() {
            assert!(vm.guest_write_bytes(BUF + 4 * i as u64, &word.to_le_bytes()));
        }
        assert_eq!(client.mach_msg(&mut vm, BUF, 24, 0, 0, 0, 0x11, 0), 0);
    }
    assert_eq!(worker.stats().unwrap().messages, 2);
    let generation = second.service_generation(true);
    assert_ne!(generation, 0);
    assert!(!revoke_catalog_client(&kernel, &mut grants, "unknown"));
    assert!(revoke_catalog_client(&kernel, &mut grants, "first"));
    assert!(revoke_catalog_client(&kernel, &mut grants, "first"));
    assert!(first.lookup(name).is_err());
    assert!(Connection::connect(&endpoint).is_err());
    assert_eq!(worker.stats().unwrap().messages, 1);
    assert_eq!(worker.mach_msg(&mut vm, 0, 0, BUF, 64, receive, 0x102, 0), 0);
    assert_eq!(worker.last_sender(), second.pid());
    assert_eq!(second.service_generation(true), generation);
    assert_eq!(worker.stats().unwrap().messages, 0);
    assert!(revoke_catalog_client(&kernel, &mut grants, "second"));
    assert!(Connection::connect(&second_endpoint).is_err());
    assert!(!kernel.active_service(name));
    assert_eq!(kernel.wait_for_demand(name), None);
    assert!(kernel.active_service(unrelated));
    assert!(other.lookup(unrelated).is_ok());
}
