#pragma once

#include "VSRTL/core/vsrtl_adder.h"
#include "VSRTL/core/vsrtl_constant.h"
#include "VSRTL/core/vsrtl_design.h"
#include "VSRTL/core/vsrtl_logicgate.h"
#include "VSRTL/core/vsrtl_multiplexer.h"
#include "VSRTL/core/vsrtl_register.h"

#include "../../ripesvsrtlprocessor.h"

#include "processors/RISC-V/riscv.h"
#include "processors/RISC-V/rv_alu.h"
#include "processors/RISC-V/rv_branch.h"
#include "processors/RISC-V/rv_control.h"
#include "processors/RISC-V/rv_decode.h"
#include "processors/RISC-V/rv_ecallchecker.h"
#include "processors/RISC-V/rv_immediate.h"
#include "processors/RISC-V/rv_memory.h"
#include "processors/RISC-V/rv_registerfile.h"
#include "processors/RISC-V/rv5s_no_fw_hz/rv5s_no_fw_hz_exmem.h"
#include "processors/RISC-V/rv5s_no_fw_hz/rv5s_no_fw_hz_ifid.h"

#include "rv3s_hazard.h"
#include "rv3s_bypass.h"

namespace vsrtl {
namespace core {
using namespace Ripes;

/// Select between the normal next-PC and holding the current fetch PC
/// (riscv-mini PC_0, used after a load to insert a bubble).
enum class RV3SPcHold { NEXT = 0, HOLD = 1 };

/// Three-way PC source for the extended pc_select MUX.
/// Priority (encoded by hz->pcSel): HOLD > ALU > PC4.
enum class RV3SPcSrc { PC4 = 0, ALU = 1, HOLD = 2 };

/**
 * RV32I three-stage pipeline modelled after riscv-mini: Fetch -> Execute ->
 * Write-back. Execute decodes, reads registers, runs the ALU and resolves
 * control flow. Write-back performs the data memory access and the register
 * write. Instruction and data memory are Ripes memories (no cache).
 */
template <typename XLEN_T> class RV3S : public RipesVSRTLProcessor {
  static_assert(std::is_same<uint32_t, XLEN_T>::value,
                "The 3-stage model only supports RV32");
  static constexpr unsigned XLEN = sizeof(XLEN_T) * CHAR_BIT;

public:
  enum Stage { FETCH = 0, EXEC = 1, WRITEBACK = 2, STAGECOUNT };

  RV3S(const QStringList &extensions)
      : RipesVSRTLProcessor("3-Stage RISC-V Processor") {
    m_enabledISA = ISAInfoRegistry::getISA<XLenToRVISA<XLEN>()>(extensions);
    decode->setISA(m_enabledISA);

    // ============================================================
    // F Stage: combinational fetch logic + next_pc_reg
    // ============================================================

    hz->pcSel >> pc_select->select;
    pc_4->out >> pc_select->get(RV3SPcSrc::PC4);
    alu->res >> pc_select->get(RV3SPcSrc::ALU);
    next_pc_reg->out >> pc_select->get(RV3SPcSrc::HOLD);

    pc_select->out >> next_pc_reg->in;
    0 >> next_pc_reg->clear;
    1 >> next_pc_reg->enable;

    next_pc_reg->out >> pc_4->op1;
    4 >> pc_4->op2;

    next_pc_reg->out >> instr_mem->addr;
    instr_mem->setMemory(m_memory);

    // ============================================================
    // F/E Pipeline Register (fe_reg + pc)
    // ============================================================

    hz->feClear >> *efsc_or->in[0];
    ecallChecker->syscallExit >> *efsc_or->in[1];

    next_pc_reg->out >> pc->in;
    1 >> pc->enable;
    efsc_or->out >> pc->clear;

    instr_mem->data_out >> fe_reg->instr_in;
    0 >> fe_reg->pc_in;
    0 >> fe_reg->pc4_in;
    1 >> fe_reg->valid_in;
    1 >> fe_reg->enable;
    efsc_or->out >> fe_reg->clear;

    // ============================================================
    // E Stage: fe_reg + combinational execute logic
    // ============================================================

    fe_reg->instr_out >> decode->instr;
    fe_reg->instr_out >> immediate->instr;

    decode->opcode >> control->opcode;
    decode->opcode >> immediate->opcode;
    decode->r1_reg_idx >> registerFile->r1_addr;
    decode->r2_reg_idx >> registerFile->r2_addr;

    registerFile->setMemory(m_regMem);

    // WB -> E bypass for rs1 (only ALU results)
    decode->r1_reg_idx >> bypass1->rs_idx;
    registerFile->r1_out >> bypass1->rf_val;
    ew_reg->wr_reg_idx_out >> bypass1->w_idx;
    ew_reg->reg_do_write_out >> bypass1->w_wen;
    ew_reg->valid_out >> bypass1->w_valid;
    ew_reg->reg_wr_src_ctrl_out >> bypass1->w_src;
    ew_reg->alures_out >> bypass1->w_alu;

    // WB -> E bypass for rs2 (only ALU results)
    decode->r2_reg_idx >> bypass2->rs_idx;
    registerFile->r2_out >> bypass2->rf_val;
    ew_reg->wr_reg_idx_out >> bypass2->w_idx;
    ew_reg->reg_do_write_out >> bypass2->w_wen;
    ew_reg->valid_out >> bypass2->w_valid;
    ew_reg->reg_wr_src_ctrl_out >> bypass2->w_src;
    ew_reg->alures_out >> bypass2->w_alu;

    // ALU operand selection
    bypass1->out >> alu_op1_src->get(AluSrc1::REG1);
    pc->out >> alu_op1_src->get(AluSrc1::PC);
    control->alu_op1_ctrl >> alu_op1_src->select;

    bypass2->out >> alu_op2_src->get(AluSrc2::REG2);
    immediate->imm >> alu_op2_src->get(AluSrc2::IMM);
    control->alu_op2_ctrl >> alu_op2_src->select;

    // ALU computation
    alu_op1_src->out >> alu->op1;
    alu_op2_src->out >> alu->op2;
    control->alu_ctrl >> alu->ctrl;

    // Branch condition evaluation
    control->comp_ctrl >> branch->comp_op;
    bypass1->out >> branch->op1;
    bypass2->out >> branch->op2;

    // Control flow decision (feeds back to F stage)
    branch->res >> *br_and->in[0];
    control->do_branch >> *br_and->in[1];
    br_and->out >> *controlflow_or->in[0];
    control->do_jump >> *controlflow_or->in[1];

    // ============================================================
    // E/W Pipeline Register (ew_reg)
    // Latches: ALU result, store data, memory/register write controls
    // ============================================================
    1 >> ew_reg->enable;
    // An exiting W-stage ECALL must discard the younger E-stage instruction.
    ecallChecker->syscallExit >> ew_reg->clear;
    1 >> ew_opcode_reg->enable;
    ecallChecker->syscallExit >> ew_opcode_reg->clear;

    // Data forwarded from E stage
    pc->out >> ew_reg->pc_in;
    // Link addresses are computed in W; EXMEM's pc4 field is unused.
    0 >> ew_reg->pc4_in;
    alu->res >> ew_reg->alures_in; // Memory address or ALU result
    bypass2->out >> ew_reg->r2_in; // Store data (rs2)

    // Control signals for W stage
    control->reg_wr_src_ctrl >> ew_reg->reg_wr_src_ctrl_in;
    decode->wr_reg_idx >> ew_reg->wr_reg_idx_in;
    control->reg_do_write_ctrl >> ew_reg->reg_do_write_in;
    control->mem_do_write_ctrl >> ew_reg->mem_do_write_in;
    control->mem_do_read_ctrl >> ew_reg->mem_do_read_in;
    control->mem_ctrl >> ew_reg->mem_op_in;
    decode->opcode >> ew_opcode_reg->in;
    fe_reg->valid_out >> ew_reg->valid_in;

    // ============================================================
    // Write-back Stage: ew_reg + combinational writeback logic
    // ============================================================

    // Data memory access (asynchronous read, synchronous write)
    // Memory request comes from ew_reg (latched from E stage)
    ew_reg->alures_out >> data_mem->addr;
    ew_reg->mem_do_write_out >> data_mem->wr_en;
    ew_reg->r2_out >> data_mem->data_in;
    ew_reg->mem_op_out >> data_mem->op;
    data_mem->mem->setMemory(m_memory);

    // Link address (riscv-mini WB_PC4 = ew_reg.pc + 4): computed in W from
    // the PC of the instruction being written back.
    ew_reg->pc_out >> wb_pc_4->op1;
    4 >> wb_pc_4->op2;

    // Register write-back data selection
    data_mem->data_out >> reg_wr_src->get(RegWrSrc::MEMREAD); // Load result
    ew_reg->alures_out >> reg_wr_src->get(RegWrSrc::ALURES);  // ALU result
    wb_pc_4->out >> reg_wr_src->get(RegWrSrc::PC4);           // JAL/JALR link
    ew_reg->reg_wr_src_ctrl_out >> reg_wr_src->select;

    // Register file write (connected to E stage register file)
    reg_wr_src->out >> registerFile->data_in;
    ew_reg->wr_reg_idx_out >> registerFile->wr_addr;
    ew_reg->reg_do_write_out >> registerFile->wr_en;

    // ============================================================
    // Hazard Control Unit
    // ============================================================
    control->mem_do_read_ctrl >> hz->ex_mem_read;
    controlflow_or->out >> hz->controlflow;

    // ============================================================
    // System Call Checker: W-stage opcode, after all older writes.
    // Cleared pipeline slots carry RVInstr::NOP, not ECALL.
    // ============================================================
    ew_opcode_reg->out >> ecallChecker->opcode;
    ecallChecker->setSyscallCallback(&m_syscallCallback);
    0 >> ecallChecker->stallEcallHandling;
  }

  // Datapath components
  SUBCOMPONENT(registerFile, TYPE(RegisterFile<XLEN, false>));
  SUBCOMPONENT(alu, TYPE(ALU<XLEN>));
  SUBCOMPONENT(control, Control);
  SUBCOMPONENT(immediate, TYPE(Immediate<XLEN>));
  SUBCOMPONENT(decode, TYPE(Decode<XLEN>));
  SUBCOMPONENT(branch, TYPE(Branch<XLEN>));
  SUBCOMPONENT(pc_4, Adder<XLEN>);    // F: sequential fetch PC+4
  SUBCOMPONENT(wb_pc_4, Adder<XLEN>); // W: JAL/JALR link = ew_reg.pc + 4
  SUBCOMPONENT(bypass1, TYPE(RV3SBypass<XLEN>));
  SUBCOMPONENT(bypass2, TYPE(RV3SBypass<XLEN>));

  // Registers
  SUBCOMPONENT(next_pc_reg, RegisterClEn<XLEN>);
  SUBCOMPONENT(pc, RegisterClEn<XLEN>);
  SUBCOMPONENT(fe_reg, TYPE(IFID<XLEN>));
  SUBCOMPONENT(ew_reg, TYPE(EXMEM<XLEN>));
  // EXMEM carries write-back controls; the syscall opcode travels beside it.
  SUBCOMPONENT(ew_opcode_reg, RegisterClEn<enumBitWidth<RVInstr>()>);

  // Multiplexers
  SUBCOMPONENT(reg_wr_src, TYPE(EnumMultiplexer<RegWrSrc, XLEN>));
  SUBCOMPONENT(pc_select, TYPE(EnumMultiplexer<RV3SPcSrc, XLEN>));
  SUBCOMPONENT(alu_op1_src, TYPE(EnumMultiplexer<AluSrc1, XLEN>));
  SUBCOMPONENT(alu_op2_src, TYPE(EnumMultiplexer<AluSrc2, XLEN>));

  // Memories
  SUBCOMPONENT(instr_mem, TYPE(ROM<XLEN, c_RVInstrWidth>));
  SUBCOMPONENT(data_mem, TYPE(RVMemory<XLEN, XLEN>));

  // Hazard / flush control
  SUBCOMPONENT(hz, TYPE(RV3SHazardUnit<RV3SPcSrc>));

  // Gates: br_and = branch && taken, controlflow_or = taken branch or jump
  SUBCOMPONENT(br_and, TYPE(And<1, 2>));
  SUBCOMPONENT(controlflow_or, TYPE(Or<1, 2>));
  // True if flushing due to load/branch, or draining after an exit syscall
  SUBCOMPONENT(efsc_or, TYPE(Or<1, 2>));

  // Address spaces
  ADDRESSSPACEMM(m_memory);
  ADDRESSSPACE(m_regMem);

  SUBCOMPONENT(ecallChecker, EcallChecker);

  // ------------------------------------------------ Ripes interface
  const ProcessorStructure &structure() const override { return m_structure; }

  unsigned int getPcForStage(StageIndex idx) const override {
    switch (idx.index()) {
    case FETCH:
      return next_pc_reg->out.uValue();
    case EXEC:
      return pc->out.uValue();
    case WRITEBACK:
      return ew_reg->pc_out.uValue();
    default:
      assert(false && "Processor does not contain stage");
    }
    Q_UNREACHABLE();
  }

  AInt nextFetchedAddress() const override {
    // When the hazard unit selects HOLD, the same address is fetched again.
    return pc_select->out.uValue();
  }

  QString stageName(StageIndex idx) const override {
    switch (idx.index()) {
    case FETCH:
      return "F";
    case EXEC:
      return "E";
    case WRITEBACK:
      return "W";
    default:
      assert(false && "Processor does not contain stage");
    }
    Q_UNREACHABLE();
  }

  StageInfo stageInfo(StageIndex stage) const override {
    bool stageValid = true;
    // Has the pipeline stage been filled?
    stageValid &= stage.index() <= m_cycleCount;

    // Has the stage been cleared (bubble / flushed)?
    switch (stage.index()) {
    case EXEC:
      stageValid &= fe_reg->valid_out.uValue();
      break;
    case WRITEBACK:
      stageValid &= ew_reg->valid_out.uValue();
      break;
    default:
      break;
    }

    // Is the stage carrying an executable PC?
    stageValid &= isExecutableAddress(getPcForStage(stage));

    // While draining after an exit syscall, nothing new is fetched.
    if (stage.index() < WRITEBACK) {
      stageValid &= !ecallChecker->isSysCallExiting();
    }

    StageInfo::State state = StageInfo::State::None;
    switch (stage.index()) {
    case EXEC:
      if (m_cycleCount > EXEC && fe_reg->valid_out.uValue() == 0) {
        state = StageInfo::State::Flushed;
      }
      break;
    case WRITEBACK:
      if (m_cycleCount > WRITEBACK && ew_reg->valid_out.uValue() == 0) {
        state = StageInfo::State::Flushed;
      }
      break;
    default:
      break;
    }

    return StageInfo({getPcForStage(stage), stageValid, state});
  }

  void setProgramCounter(AInt address) override {
    next_pc_reg->forceValue(0, address);
    propagateDesign();
  }
  void setPCInitialValue(AInt address) override {
    next_pc_reg->setInitValue(address);
  }
  AddressSpaceMM &getMemory() override { return *m_memory; }
  VInt getRegister(const std::string_view &, unsigned i) const override {
    return registerFile->getRegister(i);
  }
  void setRegister(const std::string_view &, unsigned i, VInt v) override {
    setSynchronousValue(registerFile->_wr_mem, i, v);
  }

  void finalize(FinalizeReason fr) override {
    if ((fr & FinalizeReason::exitSyscall) &&
        !ecallChecker->isSysCallExiting()) {
      m_syscallExitCycle = m_cycleCount;
    }
    ecallChecker->setSysCallExiting(ecallChecker->isSysCallExiting() ||
                                    (fr & FinalizeReason::exitSyscall));
  }
  const std::vector<StageIndex> breakpointTriggeringStages() const override {
    return {{0, FETCH}};
  }

  MemoryAccess dataMemAccess() const override {
    return memToAccessInfo(data_mem);
  }
  MemoryAccess instrMemAccess() const override {
    auto instrAccess = memToAccessInfo(instr_mem);
    instrAccess.type = MemoryAccess::Read;
    return instrAccess;
  }

  bool finished() const override {
    // Finished when no stage carries a valid instruction.
    for (int stage = FETCH; stage < STAGECOUNT; stage++) {
      if (stageInfo({0, static_cast<unsigned>(stage)}).stage_valid)
        return false;
    }
    return true;
  }

  void clockProcessor() override {
    // A W-stage ECALL restored by reverse is handled only on forward execution.
    if (handleSyscall())
      propagateDesign(); // Refresh exit clear signals before registers save.
    // An instruction retires when a valid instruction leaves W.
    if (ew_reg->valid_out.uValue() != 0 &&
        isExecutableAddress(ew_reg->pc_out.uValue())) {
      m_instructionsRetired++;
    }
    Design::clock();
  }

  void reverse() override {
    if (m_syscallExitCycle != -1 && m_cycleCount == m_syscallExitCycle) {
      ecallChecker->setSysCallExiting(false);
      m_syscallExitCycle = -1;
    }
    m_reversing = true;
    Design::reverse();
    m_reversing = false;
    m_lastSyscallCycle = -1;
    if (ew_reg->valid_out.uValue() != 0 &&
        isExecutableAddress(ew_reg->pc_out.uValue())) {
      m_instructionsRetired--;
    }
  }

  void reset() override {
    ecallChecker->setSysCallExiting(false);
    m_lastSyscallCycle = -1;
    Design::reset();
    m_syscallExitCycle = -1;
  }

  // RV32I only: no optional extensions are offered for this model.
  static ProcessorISAInfo supportsISA() {
    auto info = RVISA::supportsISA<XLEN>();
    info.supportedExtensions = QStringList();
    info.defaultExtensions = QStringList();
    return info;
  }
  std::shared_ptr<ISAInfoBase> implementsISA() const override {
    return m_enabledISA;
  }
  std::shared_ptr<const ISAInfoBase> fullISA() const override {
    return RVISA::fullISA<XLEN>();
  }

  const std::set<std::string_view> registerFiles() const override {
    std::set<std::string_view> rfs;
    rfs.insert(RVISA::GPR);
    return rfs;
  }

private:
  bool handleSyscall() {
    if (m_reversing || m_lastSyscallCycle == m_cycleCount ||
        !ew_reg->valid_out.uValue() ||
        ew_opcode_reg->out.template eValue<RVInstr>() != RVInstr::ECALL ||
        !isExecutableAddress(ew_reg->pc_out.uValue()))
      return false;
    // Mark before invoking the host: it may repropagate by writing registers.
    m_lastSyscallCycle = m_cycleCount;
    trapHandler();
    return true;
  }

  // The shared checker guards nested calls; this wrapper also guards repeated
  // propagation of the same W slot and suppresses callbacks during reverse.
  std::function<void(void)> m_syscallCallback = [this] { handleSyscall(); };
  long long m_lastSyscallCycle = -1;
  bool m_reversing = false;
  long long m_syscallExitCycle = -1;
  std::shared_ptr<ISAInfoBase> m_enabledISA;
  ProcessorStructure m_structure = {{0, STAGECOUNT}};
};

} // namespace core
} // namespace vsrtl
