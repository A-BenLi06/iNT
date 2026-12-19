// SPDX-License-Identifier: GPL-3.0-only
use super::*;

#[test]
fn parked_service_is_exclusive_and_drains_on_last_exit() {
    let kernel = Kernel::default();
    let call = |task, request| match kernel.dispatch(task, request) {
        Reply::Value(v) => v,
        _ => panic!("expected Mach result"),
    };
    let service = "org.test.restart";
    let listener = kernel.attach();
    let client = kernel.attach();
    let check_in = || Request::CheckIn(service.into());
    call(listener, check_in()).unwrap();
    call(listener, Request::CheckIn("unrelated".into())).unwrap();
    let alias = call(client, Request::Lookup(service.into())).unwrap();
    assert_eq!(call(client, check_in()), Err(13));
    kernel.detach_with_service(listener, Some(service));
    assert_eq!(call(client, Request::Lookup("unrelated".into())), Err(INVALID_NAME));
    assert_eq!(call(client, check_in()), Err(INVALID_RIGHT));

    // No replacement arrives. Include a receive right in the queued
    // message so the test also checks recursive destruction on teardown.
    let rx = call(client, Request::Allocate(1)).unwrap();
    let mut bytes = vec![0; 40];
    message::put(&mut bytes, 0, 0x80000013);
    message::put(&mut bytes, 4, 40);
    message::put(&mut bytes, 8, alias);
    message::put(&mut bytes, 24, 1);
    message::put(&mut bytes, 28, rx);
    bytes[38] = 16;
    let packet = Packet { bytes, ..Default::default() };
    call(client, Request::Send(packet, Some(0))).unwrap();
    assert_eq!(kernel.state.lock().unwrap().stats().messages, 1);
    kernel.detach_with_service(client, Some(service));
    let state = kernel.state.lock().unwrap();
    assert_eq!(state.stats(), Stats::default());
    assert!(state.services.is_empty() && state.parked.is_empty());
}
