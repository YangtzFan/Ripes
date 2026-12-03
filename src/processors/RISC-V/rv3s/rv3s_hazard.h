#pragma once

#include "VSRTL/core/vsrtl_component.h"

#include "processors/RISC-V/riscv.h"

#include "rv3s_units.h"

namespace vsrtl {
namespace core {
using namespace Ripes;

/**
 * Control unit for the 3-stage pipeline (F/E/W).
 *
 * Rules:
 *  - Load in E: hold PC and kill the in-flight fetch (riscv-mini PC_0 +
 * inst_kill).
 *  - ECALL in E while W still writes a register: stall for one cycle.
 *  - Every lambda reads only INPUT PORTS of this component; never reads
 *    another OUTPUT PORT of the same component (VSRTL evaluation order).
 */
class RV3SHazardUnit : public Component {
public:
  RV3SHazardUnit(const std::string &name, SimComponent *parent)
      : Component(name, parent) {
    setDescription("Load bubble and ecall ordering hazard control");

    // Stall E when ECALL is in E and W still has a pending register write.
    stallEcall << [this] {
      return VSRTL_VT_U(opcode.eValue<RVInstr>() == RVInstr::ECALL &&
                                w_valid.uValue() && w_wen.uValue() &&
                                w_idx.uValue() != 0
                            ? 1
                            : 0);
    };

    // PC source selection: HOLD on any stall, ALU on control flow, else PC4.
    // Absorbs controlflow so rv3s.h needs no separate select wire for
    // pc_select.
    pcSel << [this] {
      const bool load_stall = ex_mem_read.uValue() != 0;
      const bool ecall_stall = opcode.eValue<RVInstr>() == RVInstr::ECALL &&
                               w_valid.uValue() && w_wen.uValue() &&
                               w_idx.uValue() != 0;
      if (load_stall || ecall_stall)
        return VSRTL_VT_U(static_cast<unsigned>(RV3SPcSrc::HOLD));
      if (controlflow.uValue())
        return VSRTL_VT_U(static_cast<unsigned>(RV3SPcSrc::ALU));
      return VSRTL_VT_U(static_cast<unsigned>(RV3SPcSrc::PC4));
    };

    // Enable F/E register when not in ecall stall.
    feEnable << [this] {
      return VSRTL_VT_U(opcode.eValue<RVInstr>() == RVInstr::ECALL &&
                                w_valid.uValue() && w_wen.uValue() &&
                                w_idx.uValue() != 0
                            ? 0
                            : 1);
    };

    // Clear F/E register on load bubble or control-flow redirect.
    // syscall_exit is handled externally (via efsc_or) so it is NOT
    // included here — this avoids depending on ecallChecker signal
    // evaluation order.
    feClear << [this] {
      return VSRTL_VT_U(controlflow.uValue() || ex_mem_read.uValue() ? 1 : 0);
    };

    // Bubble into E/W when stalling for ecall ordering.
    ewClear << [this] {
      return VSRTL_VT_U(opcode.eValue<RVInstr>() == RVInstr::ECALL &&
                                w_valid.uValue() && w_wen.uValue() &&
                                w_idx.uValue() != 0
                            ? 1
                            : 0);
    };
  }

  INPUTPORT_ENUM(opcode, RVInstr);
  INPUTPORT(ex_mem_read, 1);
  INPUTPORT(controlflow, 1);
  INPUTPORT(w_valid, 1);
  INPUTPORT(w_wen, 1);
  INPUTPORT(w_idx, c_RVRegsBits);

  OUTPUTPORT(stallEcall, 1);
  OUTPUTPORT_ENUM(pcSel, RV3SPcSrc);
  OUTPUTPORT(feEnable, 1);
  OUTPUTPORT(feClear, 1);
  OUTPUTPORT(ewClear, 1);
};

} // namespace core
} // namespace vsrtl
