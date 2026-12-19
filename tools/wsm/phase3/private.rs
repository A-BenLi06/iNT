// SPDX-License-Identifier: GPL-3.0-only
use crate::ipc::{Kernel, Reply, Request};
use crate::session::{read_frame, write_frame};
use std::fs::File;
use std::io;
use std::os::windows::io::{FromRawHandle, RawHandle};
use std::sync::Arc;

pub(crate) struct Pipe(File, File);

impl Pipe {
    /// Takes ownership of two distinct valid pipe handles.
    pub(crate) unsafe fn from_handles(input: RawHandle, output: RawHandle) -> Self {
        unsafe { Self(File::from_raw_handle(input), File::from_raw_handle(output)) }
    }

    pub(crate) fn call(&mut self, request: Request) -> io::Result<Reply> {
        write_frame(&mut self.1, &request)?;
        read_frame(&mut self.0)
    }

    pub(crate) fn serve(self, kernel: Arc<Kernel>) {
        let task = kernel.attach();
        self.serve_task(&kernel, task, || false);
    }

    pub(crate) fn serve_task(mut self, kernel: &Kernel, task: u64, revoked: impl Fn() -> bool) {
        while let Ok(request) = read_frame(&mut self.0) {
            if revoked() {
                break;
            }
            let reply = match request {
                Request::BootExec(version) => Reply::Value(kernel.exec_boot_audit(task, version)),
                request => kernel.dispatch(task, request),
            };
            if revoked() || write_frame(&mut self.1, &reply).is_err() {
                break;
            }
        }
        kernel.detach(task);
    }
}
