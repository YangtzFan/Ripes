#pragma once

#include "VSRTL/core/vsrtl_component.h"

#include "processors/RISC-V/riscv.h"

namespace vsrtl {
namespace core {
using namespace Ripes;

/**
 * WB -> E bypass. As in riscv-mini, only a valid, register-writing instruction
 * in W whose write-back source is the ALU result is bypassed. Loads and PC+4
 * are never bypassed: loads insert a bubble, and jumps flush, so the register
 * file has been updated by the time a consumer reaches E.
 */
template <unsigned XLEN>
class RV3SBypass : public Component {
public:
  RV3SBypass(const std::string &name, SimComponent *parent)
      : Component(name, parent) {
    setDescription("Write-back to execute ALU-result bypass");
    out << [this] {
      const unsigned rs = rs_idx.uValue();
      if (rs != 0 && w_wen.uValue() && w_valid.uValue() &&
          w_idx.uValue() == rs &&
          w_src.eValue<RegWrSrc>() == RegWrSrc::ALURES) {
        return w_alu.uValue();
      }
      return rf_val.uValue();
    };
  }

  INPUTPORT(rs_idx, c_RVRegsBits);
  INPUTPORT(rf_val, XLEN);
  INPUTPORT(w_idx, c_RVRegsBits);
  INPUTPORT(w_wen, 1);
  INPUTPORT(w_valid, 1);
  INPUTPORT_ENUM(w_src, RegWrSrc);
  INPUTPORT(w_alu, XLEN);
  OUTPUTPORT(out, XLEN);
};

} // namespace core
} // namespace vsrtl
