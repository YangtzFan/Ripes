#pragma once

#include "VSRTL/core/vsrtl_component.h"

#include "rv3s_units.h"

namespace vsrtl {
namespace core {
using namespace Ripes;

/**
 * Combinational load-bubble and control-flow redirect logic for F/E/W.
 * ECALL is handled in W, after all older register writes have completed.
 */
class RV3SHazardUnit : public Component {
public:
  RV3SHazardUnit(const std::string &name, SimComponent *parent)
      : Component(name, parent) {
    setDescription("Load bubble and control-flow redirect control");

    // A load holds the fetch PC while the in-flight fetch is discarded.
    pcSel << [this] {
      if (ex_mem_read.uValue())
        return VSRTL_VT_U(static_cast<unsigned>(RV3SPcSrc::HOLD));
      if (controlflow.uValue())
        return VSRTL_VT_U(static_cast<unsigned>(RV3SPcSrc::ALU));
      return VSRTL_VT_U(static_cast<unsigned>(RV3SPcSrc::PC4));
    };

    // Exit flushing is wired separately in rv3s.h.
    feClear << [this] {
      return VSRTL_VT_U(controlflow.uValue() || ex_mem_read.uValue() ? 1 : 0);
    };
  }

  INPUTPORT(ex_mem_read, 1);
  INPUTPORT(controlflow, 1);

  OUTPUTPORT_ENUM(pcSel, RV3SPcSrc);
  OUTPUTPORT(feClear, 1);
};

} // namespace core
} // namespace vsrtl
