//! Mach timer receive ports used by CoreFoundation run loops.
use super::*;

impl DarwinProcess {
    pub(super) fn mk_timer(&mut self, trap: i32) -> u32 {
        let name = self.ctx.x[0] as u32;
        match trap {
            -91 => self.ipc.timer_create(),
            -92 => self.ipc.timer_destroy(name),
            // Leeway permits, but does not require, a later expiration.
            -93 | -95 => {
                let deadline = self.ctx.x[if trap == -93 { 1 } else { 2 }];
                self.ipc
                    .timer_arm(name, deadline, self.clock.now_ticks_24mhz())
            }
            -94 => {
                let out = self.ctx.x[1];
                match self.ipc.timer_cancel(name) {
                    Ok(deadline) if out == 0 || self.vm.write_u64(out, deadline) => 0,
                    Ok(_) => 5, // KERN_FAILURE
                    Err(kr) => kr,
                }
            }
            _ => unreachable!(),
        }
    }
}
