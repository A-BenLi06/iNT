//! Smoke-test the firmware's own graphics jobs in an isolated launchd domain.
//! A successful present establishes frame provenance, not visual login success.
//! WSM_REQUIRE_CONTENT enables the single-frame diagnostic. To exclude
//! cursor-only content set WSM_REQUIRE_STABLE_CONTENT=1. To check motion
//! also set WSM_REQUIRE_CURSOR_MOVEMENT=1,
//! extend WSM_OBSERVE_SECONDS and move the mouse inside the guest window.
#![cfg(all(windows, target_arch = "x86_64"))]

use std::io::{BufRead, BufReader};
use std::process::{Command, Stdio};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};
use wsm::surface::{CursorPresentation, Presentation};
use wsm::{ipc::Client, session::Session};
#[path = "common/directory.rs"]
mod directory;

const WINDOW_SERVER: &str =
    "/System/Library/PrivateFrameworks/SkyLight.framework/Resources/WindowServer";
const RESOLVED_SERVER: &str =
    "/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/WindowServer";
const LOGIN: &str = "/System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow";
const LOGIND: &str = "/System/Library/CoreServices/logind";

#[derive(Default, Debug)]
struct Content {
    // Count solid or cursor-sized frames, including those between polls.
    interruptions: u64,
    start: Option<Duration>,
    frames: u64,
    last_serial: u64,
}

impl Content {
    fn observe(&mut self, frame: &Presentation, elapsed: Duration) {
        assert!(frame.nonuniform_count <= frame.serial);
        assert!(frame.widespread_count <= frame.nonuniform_count);
        assert!(!frame.widespread || frame.nonuniform);
        let interruptions = frame.serial - frame.widespread_count;
        assert!(frame.serial >= self.last_serial && interruptions >= self.interruptions);
        assert!(interruptions - self.interruptions <= frame.serial - self.last_serial);
        if !frame.widespread || interruptions != self.interruptions {
            self.start = None;
            self.frames = 0;
        }
        if frame.widespread {
            if self.start.is_none() {
                self.start = Some(elapsed);
                self.frames = 1;
            } else {
                self.frames += frame.serial - self.last_serial;
            }
        }
        self.last_serial = frame.serial;
        self.interruptions = interruptions;
    }

    fn stable(&self, elapsed: Duration) -> bool {
        self.frames >= 3
            && self
                .start
                .is_some_and(|t| elapsed - t >= Duration::from_secs(5))
    }
}

#[derive(Default, Debug)]
struct Cursor {
    serial: u64,
    anchor: Option<[i32; 4]>,
    moved: bool,
}

impl Cursor {
    fn observe(&mut self, cursor: CursorPresentation, frame: &Presentation) {
        assert_eq!(
            cursor.producer_pid, frame.producer_pid,
            "unexpected cursor producer"
        );
        assert!(cursor.serial >= self.serial);
        if cursor.serial == self.serial {
            return;
        }
        self.serial = cursor.serial;
        let visible = cursor.destination.filter(|&[x, y, w, h]| {
            cursor.surface != 0
                && w > 0
                && h > 0
                && x < frame.width as i32
                && y < frame.height as i32
                && x.saturating_add(w) > 0
                && y.saturating_add(h) > 0
        });
        if let (Some([ax, ay, aw, ah]), Some([x, y, w, h])) = (self.anchor, visible)
            && (aw, ah) == (w, h)
        {
            if !self.moved && (x.abs_diff(ax) >= 32 || y.abs_diff(ay) >= 32) {
                eprintln!("WindowServer cursor moved from ({ax},{ay}) to ({x},{y}) at {cursor:?}");
                self.moved = true;
            }
        } else {
            // Hiding, an unknown position or changing cursor size is not motion.
            self.anchor = visible;
        }
    }
}

fn desktop(serial: u64, nonuniform_count: u64, nonuniform: bool) -> Presentation {
    Presentation {
        serial,
        producer_pid: 130,
        image: WINDOW_SERVER.into(),
        surface: 4,
        width: 1920,
        height: 1080,
        nonuniform,
        nonuniform_count,
        widespread: nonuniform,
        widespread_count: nonuniform_count,
    }
}

#[test]
fn stable_content_excludes_single_frames_and_unobserved_solid_swaps() {
    let mut content = Content::default();
    let seconds = Duration::from_secs;
    let flash = desktop(74, 1, true);
    content.observe(&flash, seconds(0));
    content.observe(&flash, seconds(10));
    assert!(!content.stable(seconds(10)));
    content.observe(&desktop(75, 1, false), seconds(11));
    content.observe(&desktop(76, 2, true), seconds(12));
    content.observe(&desktop(78, 4, true), seconds(14));
    assert!(!content.stable(seconds(14)));
    // One solid and one nonuniform frame arrived between samples.
    content.observe(&desktop(80, 5, true), seconds(18));
    assert!(!content.stable(seconds(18)));
    content.observe(&desktop(82, 7, true), seconds(23));
    assert!(content.stable(seconds(23)));
    content.observe(&desktop(83, 7, false), seconds(24));
    assert!(!content.stable(seconds(24)));
}

#[test]
fn cursor_only_frames_interrupt_stable_content_even_between_polls() {
    let mut content = Content::default();
    let seconds = Duration::from_secs;
    let frame = |serial, widespread_count, widespread| Presentation {
        widespread,
        widespread_count,
        ..desktop(serial, serial, true)
    };
    content.observe(&frame(1, 0, false), seconds(0));
    content.observe(&frame(9, 0, false), seconds(5));
    assert!(!content.stable(seconds(5)));
    content.observe(&frame(10, 1, true), seconds(6));
    content.observe(&frame(12, 3, true), seconds(11));
    assert!(content.stable(seconds(11)));
    // Frame 13 was cursor-only, although every frame was nonuniform.
    content.observe(&frame(14, 4, true), seconds(12));
    assert!(!content.stable(seconds(12)));
    content.observe(&frame(16, 6, true), seconds(17));
    assert!(content.stable(seconds(17)));
    content.observe(&frame(17, 6, false), seconds(18));
    assert!(!content.stable(seconds(18)));
}

#[test]
fn cursor_motion_needs_two_distinct_visible_destinations() {
    let mut cursor = Cursor::default();
    let frame = desktop(1, 0, false);
    let layer = |serial, surface, destination| CursorPresentation {
        serial,
        surface,
        destination,
        producer_pid: frame.producer_pid,
    };
    for sample in [
        layer(1, 6, Some([100, 40, 128, 128])),
        layer(2, 0, Some([0, 0, 128, 128])),
        layer(3, 7, Some([200, 40, 128, 128])),
        layer(4, 7, None),
        layer(5, 7, Some([1920, 500, 128, 128])),
        layer(6, 7, Some([0, 0, 128, 128])),
        layer(7, 8, Some([100, 80, 64, 64])),
        layer(8, 9, Some([131, 80, 64, 64])),
    ] {
        cursor.observe(sample, &frame);
        assert!(!cursor.moved);
    }
    cursor.observe(layer(9, 9, Some([132, 80, 64, 64])), &frame);
    assert!(cursor.moved);
}

#[test]
#[should_panic(expected = "unexpected cursor producer")]
fn foreign_cursor_layer_is_rejected() {
    Cursor::default().observe(
        CursorPresentation {
            serial: 1,
            producer_pid: 131,
            surface: 7,
            destination: Some([10, 20, 128, 128]),
        },
        &desktop(1, 0, false),
    );
}

#[test]
#[ignore = "needs local firmware, WSM_REIMS_DLL and an interactive Windows desktop"]
fn window_server_first_frame() {
    assert!(std::env::var_os("WSM_REIMS_DLL").is_some());
    let runtime = std::env::var_os("WSM_RUNTIME_DIR").unwrap_or_else(|| "runtime-out".into());
    let data = tempfile::tempdir().unwrap();
    directory::local_user(&data, &runtime);
    // Model an installed system with an existing local account. Only the
    // isolated fixture has finished Setup Assistant.
    std::fs::File::create_new(data.path().join("private/var/db/.AppleSetupDone")).unwrap();
    for dir in [
        "private/var/log",
        "private/var/run",
        "private/var/tmp",
        "private/tmp",
        "Library/Preferences",
        "private/var/root/Library/Caches",
        "Users/wsmtest/Library/Preferences",
        "Users/wsmtest/Library/Caches",
    ] {
        std::fs::create_dir_all(data.path().join(dir)).unwrap();
    }
    let session = Session::start_phase5(env!("CARGO_BIN_EXE_wsm-sessiond")).unwrap();
    let worker = || {
        let mut cmd = Command::new(env!("CARGO_BIN_EXE_wsm"));
        session
            .configure(&mut cmd)
            .env("WSM_DATA_DIR", data.path())
            .env("WSM_GRAPHICS_PROBE", "1")
            .args(["run", "--runtime"])
            .arg(&runtime)
            .stdin(Stdio::null());
        cmd
    };
    let mut init = worker()
        .args(["--trace-exec", "/sbin/launchd"])
        .stdout(Stdio::null())
        .stderr(Stdio::piped())
        .spawn()
        .unwrap();
    let trace = init.stderr.take().unwrap();
    let (tx, rx) = mpsc::channel();
    thread::spawn(move || {
        for bytes in BufReader::new(trace).split(b'\n').map_while(Result::ok) {
            let text = String::from_utf8_lossy(&bytes);
            eprintln!("{text}");
            if let Some((_, msg)) = text.split_once("[wsm] exec pid=")
                && let Some((pid, path)) = msg.split_once(" path=")
                && let Ok(pid) = pid.parse::<u32>()
            {
                let _ = tx.send((pid, path.trim().to_string()));
            }
        }
    });
    // The first boot can spend several minutes enumerating the physical
    // display and building Vulkan pipelines before the first SwapBegin.
    let deadline = Instant::now() + Duration::from_secs(600);
    let mut jobs = std::collections::HashMap::new();
    let mut observer = None;
    // logind requests a dedicated console instance of the multi-instance
    // loginwindow job. Kickstarting its base label creates a second session.
    for image in [LOGIND, WINDOW_SERVER, LOGIN] {
        if image == WINDOW_SERVER {
            let mut ctl = worker()
                .args([
                    "/usr/bin/env",
                    "XBS_DISABLE_LIBINFO=YES",
                    "/bin/launchctl",
                    "kickstart",
                    "system/com.apple.WindowServer",
                ])
                .spawn()
                .unwrap();
            loop {
                if let Some(status) = ctl.try_wait().unwrap() {
                    assert!(status.success(), "kickstart WindowServer returned {status}");
                    break;
                }
                assert!(
                    Instant::now() < deadline,
                    "kickstart WindowServer timed out"
                );
                thread::sleep(Duration::from_millis(50));
            }
        }
        while !jobs.contains_key(image) {
            let (pid, path) = rx
                .recv_timeout(deadline.saturating_duration_since(Instant::now()))
                .unwrap_or_else(|e| panic!("waiting for {image}: {e}"));
            jobs.entry(if path == RESOLVED_SERVER {
                WINDOW_SERVER.to_string()
            } else {
                path
            })
            .or_insert(pid);
        }
        let ipc =
            observer.get_or_insert_with(|| Client::connect(session.connect().unwrap()).unwrap());
        assert!(
            ipc.process_alive(jobs[image]),
            "{image} exited during startup"
        );
    }
    let mut ipc = observer.unwrap();
    let mut presented = None;
    let mut saw_content = false;
    let mut saw_widespread = false;
    let mut content = Content::default();
    let mut cursor = Cursor::default();
    let require_stable = std::env::var("WSM_REQUIRE_STABLE_CONTENT").as_deref() == Ok("1");
    let require_movement = std::env::var("WSM_REQUIRE_CURSOR_MOVEMENT").as_deref() == Ok("1");
    let observe = std::env::var("WSM_OBSERVE_SECONDS")
        .map(|s| {
            s.parse::<u64>()
                .expect("WSM_OBSERVE_SECONDS must be an integer")
        })
        .unwrap_or(10)
        .max(10);
    loop {
        assert!(init.try_wait().unwrap().is_none(), "launchd exited");
        for path in [LOGIND, WINDOW_SERVER, LOGIN] {
            assert!(
                ipc.process_alive(jobs[path]),
                "{path} PID {} exited",
                jobs[path]
            );
        }
        if let Some(frame) = ipc.last_presentation().unwrap() {
            assert_eq!(frame.producer_pid, jobs[WINDOW_SERVER]);
            assert!(matches!(
                frame.image.as_str(),
                WINDOW_SERVER | RESOLVED_SERVER
            ));
            assert!(frame.width > 0 && frame.height > 0);
            if frame.nonuniform_count > 0 && !saw_content {
                eprintln!("WindowServer nonuniform content detected by frame {frame:?}");
                saw_content = true;
            }
            if frame.widespread_count > 0 && !saw_widespread {
                eprintln!("WindowServer widespread content detected by frame {frame:?}");
                saw_widespread = true;
            }
            if presented.is_none() {
                eprintln!("WindowServer frame {frame:?}");
                presented = Some(Instant::now());
            }
            let elapsed = presented.unwrap().elapsed();
            content.observe(&frame, elapsed);
            if let Some(layer) = ipc.last_cursor_presentation().unwrap() {
                cursor.observe(layer, &frame);
            }
            if elapsed >= Duration::from_secs(observe) {
                eprintln!("WindowServer last frame {frame:?}");
                eprintln!(
                    "WindowServer after {elapsed:?} stable={} {content:?} {cursor:?}",
                    content.stable(elapsed)
                );
                assert!(
                    !require_stable || content.stable(elapsed),
                    "expected at least three consecutive desktop frames with color variation beyond one 256×256 cursor and five seconds of uninterrupted content at observation end"
                );
                assert!(
                    !require_movement || cursor.moved,
                    "no visible WindowServer cursor displacement of at least 32 pixels on either axis"
                );
                if std::env::var_os("WSM_REQUIRE_CONTENT").is_some() {
                    assert!(
                        saw_content,
                        "only solid-color desktop frames were presented"
                    );
                }
                break;
            }
        } else {
            assert!(Instant::now() < deadline, "no WindowServer frame presented");
        }
        thread::sleep(Duration::from_millis(100));
    }
}
