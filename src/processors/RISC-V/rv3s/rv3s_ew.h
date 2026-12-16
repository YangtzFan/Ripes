#pragma once

#include "../rv5s_no_fw_hz/rv5s_no_fw_hz_exmem.h"
#include "../riscv.h"

namespace vsrtl {
namespace core {
using namespace Ripes;

// E/W state, including the opcode used by W-stage syscall handling.
// All fields share the same clear and enable signals.
template <unsigned XLEN>
class RV3S_EW : public EXMEM<XLEN> {
public:
  RV3S_EW(const std::string &name, SimComponent *parent)
      : EXMEM<XLEN>(name, parent) {
    CONNECT_REGISTERED_CLEN_INPUT(opcode, this->clear, this->enable);
  }

  // Control
  REGISTERED_CLEN_INPUT(opcode, enumBitWidth<RVInstr>());
};

} // namespace core
} // namespace vsrtl
