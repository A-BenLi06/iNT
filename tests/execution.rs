#![cfg(all(windows, target_arch = "x86_64"))]

use wsm::{Cpu, Engine, Machine, Memory};

const ENTRY: u64 = 0x1_0000_0000;
const DATA: u64 = 0x4000;
const SVC: u32 = 0xd400_1001;

fn pair(words: &[u32]) -> [Machine; 2] {
    std::array::from_fn(|_| Machine::new(ENTRY, words, Memory::new(DATA, 64)).unwrap())
}

fn compare([slow, fast]: &mut [Machine; 2], budget: u64) -> Result<Option<i32>, String> {
    let expected = slow.run(Engine::Interpreter, budget);
    let actual = fast.run(Engine::Jit, budget);
    assert_eq!(slow.cpu, fast.cpu);
    assert_eq!(slow.kernel, fast.kernel);
    assert_eq!(slow.memory, fast.memory);
    assert_eq!(expected, actual);
    actual
}

#[test]
fn arithmetic_flags_and_widths() {
    for opcode in [0x3100_0400, 0x7100_0400, 0xb100_0400, 0xf100_0400] {
        let mut machines = pair(&[opcode]);
        for value in [
            0,
            1,
            2,
            0x7fff_ffff,
            0x8000_0000,
            0xffff_ffff,
            i64::MAX as u64,
            1 << 63,
            u64::MAX,
        ] {
            for machine in &mut machines {
                machine.cpu.pc = ENTRY;
                machine.cpu.x[0] = value;
            }
            compare(&mut machines, 1).unwrap();
        }
    }
}

#[test]
fn all_load_store_sizes_and_precise_faults() {
    for scale in 0..4 {
        let size = 1 << scale;
        let store = 0x3900_0420 | (scale << 30);
        let mut machines = pair(&[
            0x9100_0463,           // add x3, x3, #1
            store,                 // str[b/h] w0/x0, [x1, #size]
            store | (1 << 22) | 2, // ldr into w2/x2
        ]);
        for offset in [0, 1, 64 - size, 65 - size, 64, u64::MAX] {
            for machine in &mut machines {
                machine.cpu = Cpu {
                    pc: ENTRY,
                    ..Default::default()
                };
                machine.cpu.x[0] = 0xfedc_ba98_7654_3210;
                machine.cpu.x[1] = DATA.wrapping_add(offset).wrapping_sub(size);
            }
            let result = compare(&mut machines, 3);
            assert_eq!(result.is_ok(), offset <= 64 - size);
            assert_eq!(machines[1].cpu.x[3], 1);
            if result.is_err() {
                assert_eq!(machines[1].cpu.pc, ENTRY + 4);
            }
        }
    }
    let mut machines = pair(&[0xf940_03ff]); // LDR XZR, [SP] must still fault
    assert!(compare(&mut machines, 1).is_err());
}

#[test]
fn loops_respect_instruction_budget_and_resume() {
    let mut machines = pair(&[0xf100_0400, 0x54ff_ffe1, 0x1400_0000]); // subs, b.ne, b .
    for machine in &mut machines {
        machine.cpu.x[0] = 50;
    }
    for budget in [0, 1, 7, 33, 58, 1, 10000] {
        assert_eq!(compare(&mut machines, budget), Ok(None));
    }
    assert_eq!(machines[1].cpu.pc, ENTRY + 8);
    assert_eq!(machines[1].cpu.x[0], 0);
}

#[test]
fn fault_after_a_linked_loop_keeps_last_completed_iteration() {
    let mut machines = pair(&[
        0xf940_0020, // ldr x0, [x1]
        0x9100_2021, // add x1, x1, #8
        0xb5ff_ffc0, // cbnz x0, -8
    ]);
    for machine in &mut machines {
        machine.cpu.x[1] = DATA;
        assert!(machine.memory.write(DATA, &[0xab; 64]));
    }
    assert!(compare(&mut machines, 100).is_err());
    assert_eq!(machines[1].cpu.x[1], DATA + 64);
    assert_eq!(machines[1].cpu.pc, ENTRY);
}

#[test]
fn unsupported_word_is_reported_only_when_reached() {
    let mut machines = pair(&[0x3400_0040, 0, 0xd280_00e0, 0]); // cbz w0,+8 / movz x0,7
    assert!(compare(&mut machines, 8).is_err());
    assert_eq!(machines[1].cpu.x[0], 7);
    assert_eq!(machines[1].cpu.pc, ENTRY + 12);
}

#[test]
fn bsd_failure_and_success_across_traps() {
    let mut machines = pair(&[0xd280_0090, SVC, 0xd280_0290, SVC]);
    compare(&mut machines, 2).unwrap();
    assert_eq!(machines[1].cpu.x[0], 9); // EBADF
    assert_ne!(machines[1].cpu.nzcv & (1 << 29), 0);
    compare(&mut machines, 2).unwrap();
    assert_eq!(machines[1].cpu.x[0], 100);
    assert_eq!(machines[1].cpu.nzcv & (1 << 29), 0);
}

#[test]
fn guest_creates_a_port_and_round_trips_an_inline_message() {
    // Keep X8 zero to form negative Mach trap numbers using SUB.
    let trap = |n: u32| 0xd100_0110 | n << 10;
    let words = [
        trap(26),
        SVC,
        0x9100_0009, // x9 = mach_reply_port()
        trap(28),
        SVC, // x0 = task_self_trap()
        0x9100_0121,
        0x9100_0122,
        0xd280_0283, // port, port, MAKE_SEND
        trap(21),
        SVC,
        0x9100_000a, // x10 = mach_port_insert_right(...)
        0xd288_0000,
        0xb900_0809, // x0 = DATA; str w9, [x0,#8] (destination)
        0xd280_0061,
        0xd280_0382,
        0xd280_0483, // send+receive, send 28, receive 36
        0x9100_0124,
        trap(31),
        SVC,         // receive on x9
        0xb940_0d8b, // ldr w11, [x12,#12] (saved pointer to local port)
    ];
    let mut machines = pair(&words);
    for machine in &mut machines {
        machine.cpu.x[12] = DATA;
        for (index, value) in [19u32, 28, 0, 0, 0, 42, 0x1234].iter().enumerate() {
            assert!(
                machine
                    .memory
                    .write(DATA + index as u64 * 4, &value.to_le_bytes())
            );
        }
    }
    compare(&mut machines, words.len() as u64).unwrap();
    let cpu = &machines[1].cpu;
    assert_eq!((cpu.x[10], cpu.x[0]), (0, 0));
    assert_ne!(cpu.x[9], 0);
    assert_eq!(cpu.x[11], cpu.x[9]);
    assert_eq!(
        machines[1].memory.read(DATA + 24, 12).unwrap(),
        &[0x34, 0x12, 0, 0, 0, 0, 0, 0, 8, 0, 0, 0]
    );
}
