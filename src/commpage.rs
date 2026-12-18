//! macOS ARM64 Commpage v3 (`0xFFFF_F4000` RO & `0xFFFF_FC000` RW) and 24 MHz QPC monotonic clock.

use std::time::{SystemTime, UNIX_EPOCH};

pub const COMMPAGE_RO_BASE: u64 = 0x0000_000F_FFFF_4000;
pub const COMMPAGE_RW_BASE: u64 = 0x0000_000F_FFFF_C000;
pub const COMMPAGE_PAGE_SIZE: usize = 0x4000; // 16 KiB

/// Apple Silicon standard 24 MHz CNTFRQ_EL0 (mach_timebase_info = { numer: 125, denom: 3 }).
pub const APPLE_TIMEBASE_HZ: u64 = 24_000_000;
pub const MACH_TIMEBASE_NUMER: u32 = 125;
pub const MACH_TIMEBASE_DENOM: u32 = 3;

/// Offset of `_COMM_PAGE_CPU_QUIESCENT_COUNTER` inside the RW commpage.
pub const COMM_PAGE_CPU_QUIESCENT_COUNTER_OFF: usize = 0x180;
/// Offset of `_COMM_PAGE_APPROX_TIME` inside the RW commpage.
pub const COMM_PAGE_APPROX_TIME_OFF: usize = 0x0C0;

/// CPUFAMILY_ARM_FIRESTORM_ICESTORM (Apple M1).
pub const CPUFAMILY_ARM_M1: u32 = 0x1B58_8BB3;

/// Monotonic 24 MHz virtual hardware clock backed by Win32 `QueryPerformanceCounter`.
#[derive(Debug, Clone)]
pub struct HostClock {
    freq: u64,
    start_qpc: u64,
    boot_usec: u64,
    last_quiescent_tick: u64,
    quiescent_counter: u64,
}

impl Default for HostClock {
    fn default() -> Self {
        Self::new()
    }
}

impl HostClock {
    pub fn new() -> Self {
        let (freq, start_qpc) = query_qpc_freq_and_now();
        let now_usec = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_micros() as u64)
            .unwrap_or(1_700_000_000_000_000);
        // Report boot time as 60 seconds before process launch so uptime > 0.
        let boot_usec = now_usec.saturating_sub(60_000_000);
        Self {
            freq: freq.max(1),
            start_qpc,
            boot_usec,
            last_quiescent_tick: 0,
            quiescent_counter: 1,
        }
    }

    /// Return current 24 MHz monotonic ticks (shared by `CNTVCT_EL0`, `CNTPCT_EL0`, `w16 = -3/-4`).
    pub fn now_ticks_24mhz(&self) -> u64 {
        let now = query_qpc_now();
        let delta = now.saturating_sub(self.start_qpc);
        ((delta as u128 * APPLE_TIMEBASE_HZ as u128) / self.freq as u128) as u64
    }

    pub fn boot_time_usec(&self) -> u64 {
        self.boot_usec
    }

    /// Current Unix wall-clock `(tv_sec, tv_usec)`.
    pub fn wall_time_sec_usec(&self) -> (i64, i32) {
        let dur = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap_or_default();
        (dur.as_secs() as i64, dur.subsec_micros() as i32)
    }

    /// Advance `_COMM_PAGE_CPU_QUIESCENT_COUNTER` at <= 250 Hz (every 4 ms = 96,000 ticks at 24 MHz)
    /// so `libdispatch`'s `dispatch_once` / `os_once` state machine converges to `~0`.
    pub fn tick_quiescent(&mut self) -> (u64, u64) {
        let now = self.now_ticks_24mhz();
        const FOUR_MS_TICKS: u64 = APPLE_TIMEBASE_HZ / 250; // 96_000 ticks
        if now.saturating_sub(self.last_quiescent_tick) >= FOUR_MS_TICKS || self.quiescent_counter == 1 {
            self.last_quiescent_tick = now;
            self.quiescent_counter = self.quiescent_counter.wrapping_add(1);
        }
        (now, self.quiescent_counter)
    }
}

/// Build the initial 16 KiB ARM64 Commpage v3 image (populated identically for RO & RW bases;
/// RW base receives live `_COMM_PAGE_APPROX_TIME` and `_COMM_PAGE_CPU_QUIESCENT_COUNTER` updates).
pub fn build_commpage_image(clock: &HostClock) -> [u8; COMMPAGE_PAGE_SIZE] {
    let mut page = [0u8; COMMPAGE_PAGE_SIZE];

    // +0x000: _COMM_PAGE_SIGNATURE ("commpage 64-bit\0")
    page[0x000..0x010].copy_from_slice(b"commpage 64-bit\0");

    // +0x010: _COMM_PAGE_CPU_CAPABILITIES64 (aligned with x86sim/dynarmic supported features;
    // excludes SME, AMX, TPRO)
    let caps64: u64 = (1 << 0)  // AdvSIMD
        | (1 << 1)              // AdvSIMD_HPFPCvt
        | (1 << 2)              // FP16
        | (1 << 4)              // FMA
        | (1 << 6)              // AES
        | (1 << 7)              // SHA1
        | (1 << 8)              // SHA2
        | (1 << 9)              // CRC32
        | (1 << 10)             // Atomics (LSE)
        | (1 << 12)             // RDM
        | (1 << 13)             // DotProd
        | (1 << 14)             // SHA512
        | (1 << 15)             // SHA3
        | (1 << 16)             // LRCPC (LDAPR)
        | (1 << 18);            // JSCVT (FJCVTZS)
    page[0x010..0x018].copy_from_slice(&caps64.to_le_bytes());

    // +0x01E: _COMM_PAGE_VERSION (ARM64 commpage version = 3)
    page[0x01E..0x020].copy_from_slice(&3u16.to_le_bytes());

    // +0x020: _COMM_PAGE_CPU_CAPABILITIES (low 32 bits)
    page[0x020..0x024].copy_from_slice(&(caps64 as u32).to_le_bytes());

    // +0x022 / +0x02F / +0x034..+0x036: CPU counts & page shifts
    page[0x022] = 1; // NCPUS
    page[0x024] = 14; // USER_PAGE_SHIFT_32 (16 KiB)
    page[0x025] = 14; // USER_PAGE_SHIFT_64 (16 KiB)
    page[0x026..0x028].copy_from_slice(&64u16.to_le_bytes()); // CACHE_LINESIZE = 64
    page[0x02F] = 1; // CPU_CLUSTERS (macOS 14+ / xzone malloc requires >= 1 cluster!)

    page[0x034] = 1; // ACTIVE_CPUS
    page[0x035] = 1; // PHYSICAL_CPUS
    page[0x036] = 1; // LOGICAL_CPUS

    // +0x038: _COMM_PAGE_MEMORY_SIZE (8 GiB)
    let mem_size: u64 = 8u64 * 1024 * 1024 * 1024;
    page[0x038..0x040].copy_from_slice(&mem_size.to_le_bytes());

    // +0x040: _COMM_PAGE_CPUFAMILY (Apple M1)
    page[0x040..0x044].copy_from_slice(&CPUFAMILY_ARM_M1.to_le_bytes());

    // +0x088: _COMM_PAGE_TIMEBASE_OFFSET = 0
    page[0x088..0x090].copy_from_slice(&0u64.to_le_bytes());
    // +0x090: _COMM_PAGE_USER_TIMEBASE = 1 (use CNTVCT_EL0 directly)
    page[0x090] = 1;
    // +0x091: _COMM_PAGE_CONT_HWCLOCK = 1
    page[0x091] = 1;
    // +0x092: _COMM_PAGE_KERNEL_PAGE_SHIFT = 14 (16 KiB)
    page[0x092] = 14;

    // +0x0C0: _COMM_PAGE_APPROX_TIME
    let now_ticks = clock.now_ticks_24mhz();
    page[COMM_PAGE_APPROX_TIME_OFF..COMM_PAGE_APPROX_TIME_OFF + 8]
        .copy_from_slice(&now_ticks.to_le_bytes());
    // +0x0C8: _COMM_PAGE_BOOTTIME_USEC
    page[0x0C8..0x0D0].copy_from_slice(&clock.boot_time_usec().to_le_bytes());
    // +0x0D0: _COMM_PAGE_APPROX_TIME_SUPPORTED = 1
    page[0x0D0] = 1;
    // +0x0D8: _COMM_PAGE_CONT_TIMEBASE = 0
    page[0x0D8..0x0E0].copy_from_slice(&0u64.to_le_bytes());

    // +0x180: _COMM_PAGE_CPU_QUIESCENT_COUNTER
    page[COMM_PAGE_CPU_QUIESCENT_COUNTER_OFF..COMM_PAGE_CPU_QUIESCENT_COUNTER_OFF + 8]
        .copy_from_slice(&1u64.to_le_bytes());

    page
}

#[cfg(windows)]
fn query_qpc_freq_and_now() -> (u64, u64) {
    use windows_sys::Win32::System::Performance::{
        QueryPerformanceCounter, QueryPerformanceFrequency,
    };
    let mut freq: i64 = 0;
    let mut now: i64 = 0;
    unsafe {
        QueryPerformanceFrequency(&mut freq);
        QueryPerformanceCounter(&mut now);
    }
    (freq.max(1) as u64, now.max(0) as u64)
}

#[cfg(windows)]
fn query_qpc_now() -> u64 {
    use windows_sys::Win32::System::Performance::QueryPerformanceCounter;
    let mut now: i64 = 0;
    unsafe {
        QueryPerformanceCounter(&mut now);
    }
    now.max(0) as u64
}

#[cfg(not(windows))]
fn query_qpc_freq_and_now() -> (u64, u64) {
    (1_000_000_000, 0)
}

#[cfg(not(windows))]
fn query_qpc_now() -> u64 {
    0
}
