#pragma once

#include "VSRTL/core/vsrtl_component.h"
#include "VSRTL/core/vsrtl_register.h"

#include "processors/RISC-V/riscv.h"

namespace vsrtl {
namespace core {
using namespace Ripes;

/**
 * F/E stage separating register — instruction and valid bit only.
 * PC is held in a separate parallel register (pc) so that it can be
 * displayed beside fe_reg in the layout without being nested inside it.
 */
template <unsigned XLEN>
class RV3S_FE : public Component {
public:
  RV3S_FE(const std::string &name, SimComponent *parent)
      : Component(name, parent) {
    setDescription("F/E pipeline register: instruction + valid");
    CONNECT_REGISTERED_CLEN_INPUT(instr, clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(valid, clear, enable);
  }

  REGISTERED_CLEN_INPUT(instr, c_RVInstrWidth);
  REGISTERED_CLEN_INPUT(valid, 1);

  INPUTPORT(enable, 1);
  INPUTPORT(clear, 1);
};

/**
 * F/E PC register — holds the PC of the instruction currently in the
 * execute stage. Sits beside fe_reg in the layout.
 */
template <unsigned XLEN>
class RV3S_FE_PC : public Component {
public:
  RV3S_FE_PC(const std::string &name, SimComponent *parent)
      : Component(name, parent) {
    setDescription("F/E pipeline register: PC and PC+4");
    CONNECT_REGISTERED_CLEN_INPUT(pc,  clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(pc4, clear, enable);
  }

  REGISTERED_CLEN_INPUT(pc,  XLEN);
  REGISTERED_CLEN_INPUT(pc4, XLEN);

  INPUTPORT(enable, 1);
  INPUTPORT(clear, 1);
};

/**
 * E/W stage separating register. Carries the ALU result, store data and
 * all control needed by the write-back stage.
 */
template <unsigned XLEN>
class RV3S_EW : public Component {
public:
  RV3S_EW(const std::string &name, SimComponent *parent)
      : Component(name, parent) {
    setDescription("E/W pipeline register");
    CONNECT_REGISTERED_CLEN_INPUT(pc,             clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(pc4,            clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(alures,         clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(r2,             clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(reg_wr_src_ctrl,clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(wr_reg_idx,     clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(reg_do_write,   clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(mem_do_write,   clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(mem_do_read,    clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(mem_op,         clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(opcode,         clear, enable);
    CONNECT_REGISTERED_CLEN_INPUT(valid,          clear, enable);
  }

  // Data
  REGISTERED_CLEN_INPUT(pc,             XLEN);
  REGISTERED_CLEN_INPUT(pc4,            XLEN);
  REGISTERED_CLEN_INPUT(alures,         XLEN);
  REGISTERED_CLEN_INPUT(r2,             XLEN);

  // Control
  REGISTERED_CLEN_INPUT(reg_wr_src_ctrl, enumBitWidth<RegWrSrc>());
  REGISTERED_CLEN_INPUT(wr_reg_idx,      c_RVRegsBits);
  REGISTERED_CLEN_INPUT(reg_do_write,    1);
  REGISTERED_CLEN_INPUT(mem_do_write,    1);
  REGISTERED_CLEN_INPUT(mem_do_read,     1);
  REGISTERED_CLEN_INPUT(mem_op,          enumBitWidth<MemOp>());
  REGISTERED_CLEN_INPUT(opcode,          enumBitWidth<RVInstr>());
  REGISTERED_CLEN_INPUT(valid,           1);

  INPUTPORT(enable, 1);
  INPUTPORT(clear, 1);
};

} // namespace core
} // namespace vsrtl
