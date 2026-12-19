// SPDX-License-Identifier: GPL-3.0-or-later
// Extracted from iDroid kernel/ipc.h for hosts without Linux ucontext.
#pragma once
#include <cstdint>

namespace idroid::ipc {
inline constexpr uint32_t kTaskName = 0x103;
inline constexpr uint32_t kHostName = 0x203;

// mach_msg return codes.
enum : uint32_t {
  MACH_MSG_SUCCESS = 0,
  MACH_SEND_INVALID_DATA = 0x10000002,
  MACH_SEND_INVALID_DEST = 0x10000003,
  MACH_SEND_TIMED_OUT = 0x10000004,
  MACH_SEND_INVALID_RIGHT = 0x1000000a,
  MACH_SEND_INVALID_HEADER = 0x10000010,
  MACH_RCV_INVALID_NAME = 0x10004002,
  MACH_RCV_TIMED_OUT = 0x10004003,
  MACH_RCV_TOO_LARGE = 0x10004004,
  MACH_RCV_INTERRUPTED = 0x10004005,
  MACH_RCV_PORT_DIED = 0x10004009,
};

// Port rights (mach_port_type_t bits).
enum : uint32_t {
  TYPE_SEND = 1u << 16,
  TYPE_RECEIVE = 1u << 17,
  TYPE_SEND_ONCE = 1u << 18,
  TYPE_PORT_SET = 1u << 19,
  TYPE_DEAD_NAME = 1u << 20,
};

struct MsgArgs {
  uint64_t options;  // mach_msg_option64_t
  uint32_t bits, send_size, remote, local, voucher, id;
  uint64_t buf;       // user message buffer (send data and receive area)
  uint32_t rcv_size;
  uint32_t rcv_name;
  uint64_t timeout_ms;
};
} // namespace idroid::ipc
