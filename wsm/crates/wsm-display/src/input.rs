// PC set 1 make codes to USB keyboard usages. WM_KEY* carries E0 separately
// in bit 24. Preserve keypad, left/right modifier, and navigation distinctions.
fn usage(scan: u8, extended: bool) -> Option<u16> {
    if extended {
        return Some(match scan {
            0x1c => 88,
            0x1d => 228,
            0x35 => 84,
            0x37 => 70,
            0x38 => 230,
            0x47 => 74,
            0x48 => 82,
            0x49 => 75,
            0x4b => 80,
            0x4d => 79,
            0x4f => 77,
            0x50 => 81,
            0x51 => 78,
            0x52 => 73,
            0x53 => 76,
            0x5b => 227,
            0x5c => 231,
            0x5d => 101,
            _ => return None,
        });
    }
    let value = *[
        0, 41, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 45, 46, 42, 43, 20, 26, 8, 21, 23, 28, 24,
        12, 18, 19, 47, 48, 40, 224, 4, 22, 7, 9, 10, 11, 13, 14, 15, 51, 52, 53, 225, 49, 29, 27,
        6, 25, 5, 17, 16, 54, 55, 56, 229, 85, 226, 44, 57, 58, 59, 60, 61, 62, 63, 64, 65, 66, 67,
        83, 71, 95, 96, 97, 86, 92, 93, 94, 87, 89, 90, 91, 98, 99, 0, 0, 100, 68, 69,
    ]
    .get(scan as usize)?;
    (value != 0).then_some(value)
}

use std::collections::BTreeSet;
use windows::Win32::UI::WindowsAndMessaging::*;

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Input {
    Pointer { x: f64, y: f64, buttons: u32 },
    Key { usage: u16, down: bool },
    Scroll { x: f64, y: f64 },
}

#[derive(Default)]
pub(super) struct Keys {
    pressed: BTreeSet<u16>,
    pub buttons: u32,
    point: (f64, f64),
    pub events: Vec<Input>,
}

impl Keys {
    fn pointer(&mut self, buttons: u32) {
        self.buttons = buttons;
        self.events.push(Input::Pointer {
            x: self.point.0,
            y: self.point.1,
            buttons,
        });
    }

    pub fn message(&mut self, msg: u32, w: usize, l: isize, width: i32, height: i32) {
        match msg {
            WM_MOUSEMOVE | WM_LBUTTONDOWN | WM_LBUTTONUP | WM_MBUTTONDOWN | WM_MBUTTONUP
            | WM_RBUTTONDOWN | WM_RBUTTONUP | WM_XBUTTONDOWN | WM_XBUTTONUP => {
                let normalized = |value: i16, size: i32| {
                    (value as f64 / (size - 1).max(1) as f64).clamp(0.0, 1.0)
                };
                self.point = (
                    normalized(l as i16, width),
                    normalized((l >> 16) as i16, height),
                );
                let mask = (w & 3) | ((w >> 2) & 0x1c);
                self.pointer(mask as u32);
            }
            WM_MOUSEWHEEL | WM_MOUSEHWHEEL => {
                let delta = (w >> 16) as i16 as f64 / WHEEL_DELTA as f64;
                let (x, y) = if msg == WM_MOUSEWHEEL {
                    (0., delta)
                } else {
                    (delta, 0.)
                };
                self.events.push(Input::Scroll { x, y });
            }
            WM_KEYDOWN | WM_KEYUP | WM_SYSKEYDOWN | WM_SYSKEYUP => {
                if let Some(usage) = usage((l >> 16) as u8, l & (1 << 24) != 0) {
                    let down = matches!(msg, WM_KEYDOWN | WM_SYSKEYDOWN);
                    if down {
                        self.pressed.insert(usage);
                    } else {
                        self.pressed.remove(&usage);
                    }
                    self.events.push(Input::Key { usage, down });
                }
            }
            WM_KILLFOCUS | WM_CAPTURECHANGED | WM_CLOSE => {
                if self.buttons != 0 {
                    self.pointer(0);
                }
                if msg != WM_CAPTURECHANGED {
                    for usage in std::mem::take(&mut self.pressed) {
                        self.events.push(Input::Key { usage, down: false });
                    }
                }
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn scan_codes_and_focus_loss() {
        assert_eq!(usage(0x1d, false), Some(224));
        assert_eq!(usage(0x1d, true), Some(228));
        assert_eq!(usage(0x1c, false), Some(40));
        assert_eq!(usage(0x1c, true), Some(88));
        assert_eq!(usage(0x48, true), Some(82));
        assert_eq!(usage(0x48, false), Some(96));
        assert_eq!(usage(0xff, false), None);
        let mut k = Keys::default();
        k.message(WM_KEYDOWN, 0, 0x1e << 16, 4, 5);
        k.message(WM_MOUSEMOVE, 0x71, 0x0800_ffff, 4, 5);
        k.message(WM_MOUSEHWHEEL, 0xffc4_0000, 0, 4, 5);
        k.message(WM_KILLFOCUS, 0, 0, 4, 5);
        assert_eq!(
            k.events,
            [
                Input::Key {
                    usage: 4,
                    down: true
                },
                Input::Pointer {
                    x: 0.,
                    y: 1.,
                    buttons: 29
                },
                Input::Scroll { x: -0.5, y: 0. },
                Input::Pointer {
                    x: 0.,
                    y: 1.,
                    buttons: 0
                },
                Input::Key {
                    usage: 4,
                    down: false
                },
            ]
        );
    }
}
