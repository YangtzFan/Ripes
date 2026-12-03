#include <QDir>
#include <QStringList>
#include <QtTest/QTest>

#include <algorithm>
#include <array>
#include <map>
#include <vector>

#include "processorhandler.h"
#include "processorregistry.h"
#include "processors/RISC-V/rv3s/rv3s.h"
#include "ripessettings.h"
#include "rvisainfo_common.h"

using namespace Ripes;
using RV3S32 = vsrtl::core::RV3S<uint32_t>;

/**
 * RV3S (3-stage F/E/W) RV32I differential regression tests.
 * See docs_CN/rv3s-regression.md for coverage and the one-command runner.
 *
 * The JAL/JALR link value is generated in W from the PC of the instruction
 * being written back (riscv-mini: WB_PC4 = ew_reg.pc + 4). These tests check
 * that cycle by cycle, and compare architectural results / retirement order
 * against the single-cycle reference model.
 */
class tst_rv3s : public QObject {
  Q_OBJECT

private:
  struct Result {
    std::map<unsigned, VInt> regs;
    std::vector<AInt> retired;     // PCs in retirement order
    std::vector<unsigned> written; // register indices actually written
    unsigned linkWrites = 0;       // # of non-x0 PC4 write-backs observed
    std::vector<std::array<VInt, 32>> states; // register state after retirement
    std::map<AInt, unsigned> memory; // final bytes in non-text sections
    unsigned syscalls = 0;
  };

  Result run(ProcessorID id, const QString &src,
             const std::function<void()> &syscall = {});
  void compareWithReference(const QString &src, const Result &r3);

private slots:
  void tst_instructions_data();
  void tst_instructions();
  void tst_jal_jalr_link();
  void tst_link_under_stall();
  void tst_system_decode();
  void tst_ecall_writeback();
  void tst_ecall_propagation();
  void tst_riscv_tests_rv32i();
};

static constexpr unsigned s_maxCycles = 100000;

tst_rv3s::Result tst_rv3s::run(ProcessorID id, const QString &src,
                               const std::function<void()> &syscall) {
  Result res;
  ProcessorHandler::selectProcessor(id, {});
  const auto program = ProcessorHandler::getAssembler()->assembleRaw(src);
  if (program.errors.size() != 0) {
    QTest::qFail(
        ("Assembly failed: " + program.errors.toString()).toStdString().c_str(),
        __FILE__, __LINE__);
    return res;
  }
  // Deterministic host ECALL stub: compare invocation count, not host I/O.
  ProcessorHandler::getProcessorNonConst()->trapHandler = [&res, &syscall] {
    res.syscalls++;
    if (syscall)
      syscall();
  };
  ProcessorHandler::get()->loadProgram(
      std::make_shared<Program>(program.program));
  RipesSettings::getObserver(RIPES_GLOBALSIGNAL_REQRESET)->trigger();

  auto *proc = ProcessorHandler::getProcessorNonConst();
  auto *rv3s = dynamic_cast<RV3S32 *>(proc);

  while (!proc->finished() && proc->getCycleCount() < s_maxCycles) {
    bool retires = false;
    if (rv3s) {
      const bool wValid = rv3s->ew_reg->valid_out.uValue() != 0;
      const bool wWrite = rv3s->ew_reg->reg_do_write_out.uValue() != 0;
      const auto wSrc = rv3s->ew_reg->reg_wr_src_ctrl_out.eValue<RegWrSrc>();
      const AInt wPc = rv3s->ew_reg->pc_out.uValue();
      const AInt fetchPc = rv3s->next_pc_reg->out.uValue();

      // A bubble / flushed slot in W must never request a register write.
      if (!wValid && wWrite) {
        QTest::qFail("Invalid W slot requests a register write", __FILE__,
                     __LINE__);
        return res;
      }

      if (wValid && wWrite && wSrc == RegWrSrc::PC4) {
        const AInt link = rv3s->reg_wr_src->out.uValue();
        const AInt wbAdder = rv3s->wb_pc_4->out.uValue();
        if (link != wPc + 4 || wbAdder != wPc + 4) {
          QTest::qFail(QString("Link 0x%1 != W.pc+4 0x%2")
                           .arg(link, 0, 16)
                           .arg(wPc + 4, 0, 16)
                           .toStdString()
                           .c_str(),
                       __FILE__, __LINE__);
          return res;
        }
        // In this pipeline the fetch PC is always ahead of the W PC; make
        // sure the link is not derived from the fetch-stage adder.
        if (fetchPc == wPc) {
          QTest::qFail("Unexpected: fetch PC equals W PC on link write",
                       __FILE__, __LINE__);
          return res;
        }
        if (rv3s->ew_reg->wr_reg_idx_out.uValue() != 0)
          res.linkWrites++;
      }

      if (wValid && ProcessorHandler::isExecutableAddress(wPc)) {
        res.retired.push_back(wPc);
        retires = true;
      }
      if (rv3s->registerFile->wr_en.uValue() &&
          rv3s->registerFile->wr_addr.uValue() != 0)
        res.written.push_back(rv3s->registerFile->wr_addr.uValue());
    } else {
      // Single-cycle reference: the instruction at PC retires this cycle.
      const AInt pc = proc->getPcForStage({0, 0});
      if (ProcessorHandler::isExecutableAddress(pc)) {
        res.retired.push_back(pc);
        retires = true;
      }
    }
    proc->clock();
    if (retires) {
      std::array<VInt, 32> state{};
      for (unsigned i = 0; i < state.size(); ++i)
        state[i] = proc->getRegister(RVISA::GPR, i);
      res.states.push_back(state);
    }
  }
  if (!proc->finished())
    QTest::qFail("Execution never finished", __FILE__, __LINE__);

  for (unsigned i = 0; i < 32; ++i)
    res.regs[i] = proc->getRegister(RVISA::GPR, i);
  for (const auto &[name, section] : program.program.sections) {
    if (name == TEXT_SECTION_NAME)
      continue;
    for (int i = 0; i < section.data.size(); ++i) {
      const AInt address = section.address + i;
      res.memory[address] =
          ProcessorHandler::getMemory().readMemConst(address, 1);
    }
  }
  // Do not leave a callback capturing a destroyed local Result.
  proc->trapHandler = [] {};
  return res;
}

void tst_rv3s::compareWithReference(const QString &src, const Result &r3) {
  const Result ref = run(ProcessorID::RV32_SS, src);
  for (unsigned i = 0; i < 32; ++i) {
    if (r3.regs.at(i) != ref.regs.at(i)) {
      QFAIL(QString("x%1 differs: rv3s=0x%2 ref=0x%3")
                .arg(i)
                .arg(r3.regs.at(i), 0, 16)
                .arg(ref.regs.at(i), 0, 16)
                .toStdString()
                .c_str());
    }
  }
  QCOMPARE(r3.retired, ref.retired);
  QCOMPARE(r3.states.size(), ref.states.size());
  for (size_t n = 0; n < r3.states.size(); ++n) {
    for (unsigned reg = 0; reg < 32; ++reg) {
      QVERIFY2(
          r3.states[n][reg] == ref.states[n][reg],
          qPrintable(
              QString("Retirement %1, PC=0x%2, x%3: RV3S=0x%4 reference=0x%5")
                  .arg(qulonglong(n))
                  .arg(r3.retired[n], 0, 16)
                  .arg(reg)
                  .arg(r3.states[n][reg], 0, 16)
                  .arg(ref.states[n][reg], 0, 16)));
    }
  }
  QCOMPARE(r3.memory, ref.memory);
  QCOMPARE(r3.syscalls, ref.syscalls);
}

// Every implemented base instruction has its own named QtTest data row.
// Pseudo-instructions are only setup helpers; the operation under test is
// always emitted explicitly. Values include signed boundaries and wraparound.
void tst_rv3s::tst_instructions_data() {
  QTest::addColumn<QString>("source");
  const QStringList values = {"0",          "1",          "-1",
                              "2",          "31",         "32",
                              "63",         "0x7fffffff", "0x80000000",
                              "0x55555555", "0xaaaaaaaa", "0xffffffff"};
  auto row = [](const QString &name, const QString &src) {
    QTest::newRow(qPrintable(name)) << src;
  };
  const QStringList regOps = {"add", "sub", "sll", "slt", "sltu",
                              "xor", "srl", "sra", "or",  "and"};
  for (const auto &op : regOps) {
    QString src = ".text\n";
    for (const auto &a : values) {
      for (const auto &b : values) {
        src += QString("li t0, %1\nli t1, %2\n%3 t2, t0, t1\n"
                       "%3 t0, t2, t0\n%3 x0, t0, t1\n")
                   .arg(a, b, op);
      }
    }
    row(op, src);
  }
  const QStringList immOps = {"addi", "slti", "sltiu", "xori", "ori",
                              "andi", "slli", "srli",  "srai"};
  for (const auto &op : immOps) {
    const QStringList immediates =
        op.endsWith("i") && (op == "slli" || op == "srli" || op == "srai")
            ? QStringList{"0", "1", "15", "31"}
            : QStringList{"-2048", "-1", "0", "1", "2047"};
    QString src = ".text\n";
    for (const auto &a : values) {
      for (const auto &imm : immediates) {
        src += QString("li t0, %1\n%2 t1, t0, %3\n%2 t1, t1, %3\n"
                       "%2 x0, t1, %3\n")
                   .arg(a, op, imm);
      }
    }
    row(op, src);
  }
  for (const auto &op : {QString("lui"), QString("auipc")}) {
    QString src = ".text\n";
    for (const auto &imm : {"0", "1", "0x7ffff", "0x80000", "0xfffff"})
      src += QString("%1 t0, %2\naddi t1, t0, 1\n%1 x0, %2\n").arg(op, imm);
    row(op, src);
  }
  for (const auto &op : {QString("beq"), QString("bne"), QString("blt"),
                         QString("bge"), QString("bltu"), QString("bgeu")}) {
    QString src = ".text\n";
    unsigned label = 0;
    for (const auto &a : values) {
      for (const auto &b : values) {
        src += QString("li t0, %1\nli t1, %2\n%3 t0, t1, taken%4\n"
                       "addi s0, s0, 1\njal x0, done%4\n"
                       "taken%4:\naddi s1, s1, 1\ndone%4:\n")
                   .arg(a, b, op)
                   .arg(label++);
      }
    }
    // Bind the last done label to an instruction, not end-of-section.
    src += "addi x0, x0, 0\n";
    row(op, src);
  }
  for (const auto &op :
       {QString("lb"), QString("lbu"), QString("lh"), QString("lhu"),
        QString("lw"), QString("sb"), QString("sh"), QString("sw")}) {
    QString src = ".data\nbuffer: .word 0x80ff7f01, 0x8000ffff, 0, 0\n"
                  ".text\nla s0, buffer\naddi s0, s0, 8\n";
    const bool load = op.startsWith("l");
    const int width = op.endsWith("b") || op == "lbu"   ? 1
                      : op.endsWith("h") || op == "lhu" ? 2
                                                        : 4;
    for (int offset = -8; offset < 8; offset += width) {
      if (load) {
        src += QString("%1 t0, %2(s0)\nadd t1, t0, t0\n"
                       "%1 x0, %2(s0)\n")
                   .arg(op)
                   .arg(offset);
      } else {
        for (const auto &value : values) {
          src += QString("li t0, %1\n%2 t0, %3(s0)\nlw t1, -8(s0)\n"
                         "lw t2, -4(s0)\nlw t3, 0(s0)\nlw t4, 4(s0)\n")
                     .arg(value, op)
                     .arg(offset);
        }
      }
    }
    row(op, src);
  }
  row("jal", ".text\njal ra, target\naddi s0, x0, 99\n"
             "target:\naddi s1, ra, 0\njal x0, end\naddi s2, x0, 99\n"
             "end:\naddi s3, x0, 1\n");
  row("jalr", ".text\nla t0, target\naddi t0, t0, 4\n"
              "jalr ra, -4(t0)\naddi s0, x0, 99\n"
              "target:\naddi s1, ra, 0\nla t1, end\n"
              "jalr x0, 0(t1)\naddi s2, x0, 99\nend:\naddi s3, x0, 1\n");
  row("ecall", ".text\naddi a0, x0, 7\naddi a7, x0, 1\n"
               "ecall\naddi a0, a0, 1\necall\naddi a1, a0, 1\n");
  row("backward-loop", ".text\naddi t0, x0, 20\nloop:\n"
                       "addi s0, s0, 1\naddi t0, t0, -1\nbne t0, x0, loop\n");
  row("load-store-hazards", ".data\nbuffer: .word 0, 0, 0, 0\n.text\n"
                            "la s0, buffer\nli t0, 0x8000ffff\nsw t0, 0(s0)\n"
                            "lw t1, 0(s0)\nsw t1, 4(s0)\nlw t2, 4(s0)\n"
                            "beq t1, t2, equal\nsw x0, 0(s0)\nequal:\n"
                            "la t3, buffer\nsw t3, 8(s0)\nlw t4, 8(s0)\n"
                            "lw t5, 0(t4)\nadd t6, t5, t2\n");
}

void tst_rv3s::tst_instructions() {
  QFETCH(QString, source);
  const Result result = run(ProcessorID::RV32_3S, source);
  QVERIFY(!QTest::currentTestFailed());
  compareWithReference(source, result);
}

static bool wasWritten(const std::vector<unsigned> &w, unsigned idx) {
  return std::find(w.begin(), w.end(), idx) != w.end();
}

// Basic JAL/JALR link, targets, flushed slots, x0 destination, sequential
// fetch after redirects.
void tst_rv3s::tst_jal_jalr_link() {
  const QString src = R"(
.text
    la   s0, after_jal
    la   s1, after_jalr
    la   s2, jalr_tgt
    la   s3, jal_tgt
    jal  ra, jal_tgt
after_jal:
    addi t0, x0, 1
    addi t0, x0, 2
jal_tgt:
    auipc t1, 0
    jalr  t2, 0(s2)
after_jalr:
    addi t3, x0, 3
jalr_tgt:
    auipc t4, 0
    jal   x0, skip0
    addi  t5, x0, 5
skip0:
    la    a0, end0
    jalr  x0, 0(a0)
    addi  t6, x0, 6
end0:
    addi  a1, x0, 7
    addi  a2, a1, 1
)";
  const Result r = run(ProcessorID::RV32_3S, src);
  auto reg = [&](unsigned i) { return r.regs.at(i); };
  QCOMPARE(reg(1), reg(8));   // ra == &after_jal   (jal PC + 4)
  QCOMPARE(reg(7), reg(9));   // t2 == &after_jalr  (jalr PC + 4)
  QCOMPARE(reg(6), reg(19));  // t1 == &jal_tgt     (jal target)
  QCOMPARE(reg(29), reg(18)); // t4 == &jalr_tgt    (jalr target)
  QCOMPARE(reg(0), VInt(0));
  QCOMPARE(reg(12), VInt(8));              // sequential fetch after redirects
  for (unsigned idx : {5u, 28u, 30u, 31u}) // t0, t3, t5, t6: flushed
    QVERIFY2(!wasWritten(r.written, idx), "Flushed instruction wrote back");
  QVERIFY(!wasWritten(r.written, 0));
  QCOMPARE(r.linkWrites, 2u); // jal x0 / jalr x0 do not count (rd == 0)
  compareWithReference(src, r);
}

// Links produced around load bubbles and W-stage ECALL handling.
void tst_rv3s::tst_link_under_stall() {
  const QString src = R"(
.data
ptr: .word 0
.text
    la   s2, tgt
    la   s4, ptr
    sw   s2, 0(s4)
    la   s0, after1
    lw   a3, 0(s4)
    jal  ra, mid
after1:
    addi t0, x0, 1
mid:
    la   s1, after2
    lw   a4, 0(s4)
    jalr t2, 0(a4)
after2:
    addi t3, x0, 3
tgt:
    la   s5, after3
    addi a7, x0, 1
    ecall
    jal  s6, last
after3:
    addi t5, x0, 5
last:
    addi a1, s6, 0
    addi a2, ra, 0
)";
  const Result r = run(ProcessorID::RV32_3S, src);
  auto reg = [&](unsigned i) { return r.regs.at(i); };
  QCOMPARE(reg(1), reg(8));   // ra == &after1   (jal after load bubble)
  QCOMPARE(reg(7), reg(9));   // t2 == &after2   (jalr on load result)
  QCOMPARE(reg(22), reg(21)); // s6 == &after3   (jal after ecall)
  QCOMPARE(reg(11), reg(21)); // link visible to following instructions
  QCOMPARE(reg(12), reg(8));
  QCOMPARE(reg(0), VInt(0));
  for (unsigned idx : {5u, 28u, 30u})
    QVERIFY2(!wasWritten(r.written, idx), "Flushed instruction wrote back");
  QCOMPARE(r.linkWrites, 3u);
  compareWithReference(src, r);
}

// SYSTEM encodings follow the shared decoder, not privileged ISA semantics.
// Use raw words because the assembler does not expose all these mnemonics.
void tst_rv3s::tst_system_decode() {
  for (const auto *encoding : {"0x00000073", "0x00100073", "0x30200073",
                               "0x300110f3"}) { // ECALL, EBREAK, MRET, CSRRW
    const QString src = QString(".text\naddi a7, x0, 1\n.word %1\n"
                                "addi s0, x0, 7\n")
                            .arg(encoding);
    const Result result = run(ProcessorID::RV32_3S, src);
    QVERIFY(!QTest::currentTestFailed());
    QVERIFY(result.syscalls > 0);
    QCOMPARE(result.regs.at(8), VInt(7));
    compareWithReference(src, result);
    QVERIFY(!QTest::currentTestFailed());
  }
}

// Host callbacks must see committed arguments, run in W, and make return
// registers/memory visible to the immediately following instruction. Exit must
// squash younger stores, register writes, jumps and ECALLs.
void tst_rv3s::tst_ecall_writeback() {
  const QString src = R"(
.data
buffer: .word 0
.text
    la s0, buffer
    addi a0, x0, 7
    addi a7, x0, 1
    ecall
    addi s1, a0, 1
    addi a7, x0, 2
    ecall
    sw a0, 0(s0)
    addi a7, x0, 3
    ecall
    lw s2, 0(s0)
    addi a7, x0, 4
    ecall
    bne a0, x0, wrong
    addi s3, x0, 9
    jal x0, done
wrong:
    addi s3, x0, 99
done:
    addi a0, x0, 10
    ecall
    addi a7, x0, 10
    ecall
    addi s4, x0, 99
)";
  std::vector<VInt> services;
  const Result r = run(ProcessorID::RV32_3S, src, [&] {
    auto *p = dynamic_cast<RV3S32 *>(ProcessorHandler::getProcessorNonConst());
    QVERIFY(p != nullptr);
    QVERIFY(p->ew_reg->valid_out.uValue());
    QCOMPARE(p->ew_opcode_reg->out.eValue<RVInstr>(), RVInstr::ECALL);
    QCOMPARE(p->ecallChecker->stallEcallHandling.uValue(), VInt(0));
    const VInt service = p->getRegister(RVISA::GPR, 17);
    services.push_back(service);
    if (service == 1) {
      QCOMPARE(p->getRegister(RVISA::GPR, 10), VInt(7));
      p->setRegister(RVISA::GPR, 10, 41);
    } else if (service == 2) {
      p->setRegister(RVISA::GPR, 10, 55);
    } else if (service == 3) {
      QCOMPARE(ProcessorHandler::getMemory().readMemConst(
                   p->getRegister(RVISA::GPR, 8), 4),
               VInt(55));
      ProcessorHandler::writeMem(p->getRegister(RVISA::GPR, 8), 77, 4);
    } else if (service == 4) {
      p->setRegister(RVISA::GPR, 10, 0);
    } else if (service == 10) {
      p->finalize(RipesProcessor::FinalizeReason::exitSyscall);
    }
  });
  QVERIFY(!QTest::currentTestFailed());
  QCOMPARE(services, (std::vector<VInt>{1, 2, 3, 4, 4, 10}));
  QCOMPARE(r.regs.at(9), VInt(42));  // ALU consumes returned a0
  QCOMPARE(r.regs.at(18), VInt(77)); // load consumes host-written memory
  QCOMPARE(r.regs.at(19), VInt(9));  // branch sees returned a0
  QCOMPARE(r.regs.at(20), VInt(0));  // exit squashes younger register write

  for (const QString &younger :
       {QString("sw a0, 0(s0)"), QString("ecall"), QString("jal ra, target")}) {
    const QString exitSrc = ".data\nbuffer: .word 123\n.text\n"
                            "la s0, buffer\naddi a0, x0, 99\n"
                            "addi a7, x0, 10\necall\n" +
                            younger + "\ntarget:\naddi s1, x0, 99\n";
    const Result exited = run(ProcessorID::RV32_3S, exitSrc, [&] {
      ProcessorHandler::getProcessorNonConst()->finalize(
          RipesProcessor::FinalizeReason::exitSyscall);
    });
    QVERIFY(!QTest::currentTestFailed());
    QCOMPARE(exited.syscalls, 1u);
    QCOMPARE(exited.regs.at(1), VInt(0));
    QCOMPARE(exited.regs.at(9), VInt(0));
    QCOMPARE(exited.memory.at(exited.regs.at(8)), 123u);
  }
}

void tst_rv3s::tst_ecall_propagation() {
  ProcessorHandler::selectProcessor(ProcessorID::RV32_3S, {});
  const auto assembled = ProcessorHandler::getAssembler()->assembleRaw(
      ".text\naddi a7, x0, 1\necall\naddi s0, x0, 7\n");
  QVERIFY(assembled.errors.size() == 0);
  auto *p = dynamic_cast<RV3S32 *>(ProcessorHandler::getProcessorNonConst());
  QVERIFY(p != nullptr);
  unsigned calls = 0;
  // Keep capture storage alive even if a test assertion returns early.
  auto count = std::make_shared<unsigned>(0);
  p->trapHandler = [count] { ++*count; };
  ProcessorHandler::get()->loadProgram(
      std::make_shared<Program>(assembled.program));
  RipesSettings::getObserver(RIPES_GLOBALSIGNAL_REQRESET)->trigger();
  p->setReverseStackSize(32);
  while (*count == 0 && p->getCycleCount() < 20)
    p->RipesProcessor::clock();
  QCOMPARE(*count, 1u);
  p->propagate();
  p->setRegister(RVISA::GPR, 10, 123);
  p->propagate();
  QCOMPARE(*count, 1u); // no repeated call while ECALL remains in W
  p->RipesProcessor::clock();
  calls = *count;
  QVERIFY(p->canReverse());
  p->reverse();
  QCOMPARE(*count, calls); // reverse restores W=ECALL without a host call
  QCOMPARE(p->ew_opcode_reg->out.eValue<RVInstr>(), RVInstr::ECALL);
  p->RipesProcessor::clock();
  QCOMPARE(*count, calls + 1); // forward replay handles the restored ECALL
  p->trapHandler = [] {};

  // A SYSTEM word in non-executable data adjacent to .text must not call host
  // while the pipeline drains beyond the last executable instruction.
  ProcessorHandler::selectProcessor(ProcessorID::RV32_3S, {});
  const auto dataProgram = ProcessorHandler::getAssembler()->assembleRaw(
      ".text\naddi s0, x0, 1\n.data\n.word 0x00000073\n");
  QVERIFY(dataProgram.errors.size() == 0);
  auto program = std::make_shared<Program>(dataProgram.program);
  program->sections.at(".data").address = 4;
  p = dynamic_cast<RV3S32 *>(ProcessorHandler::getProcessorNonConst());
  *count = 0;
  p->trapHandler = [count] { ++*count; };
  ProcessorHandler::get()->loadProgram(program);
  RipesSettings::getObserver(RIPES_GLOBALSIGNAL_REQRESET)->trigger();
  while (!p->finished() && p->getCycleCount() < 20)
    p->RipesProcessor::clock();
  QVERIFY(p->finished());
  QCOMPARE(*count, 0u);
  p->trapHandler = [] {};
}

// Run the bundled RV32I riscv-tests (no M/F/C) on RV3S.
void tst_rv3s::tst_riscv_tests_rv32i() {
  const auto dir = QDir(RISCV32_TEST_DIR);
  // Explicit allowlist: do not silently select M/F fixtures or silently
  // change coverage when files are added to the upstream test directory.
  const QStringList tests = {
      "add.s", "addi.s", "and.s",   "andi.s",   "brk_syscall.s", "jalr.s",
      "lui.s", "or.s",   "ori.s",   "simple.s", "sll.s",         "slli.s",
      "slt.s", "slti.s", "sltiu.s", "sltu.s",   "sra.s",         "srai.s",
      "srl.s", "srli.s", "sub.s",   "xor.s",    "xori.s"};
  for (const auto &test : tests) {
    qInfo() << "Running" << test;
    QFile f(dir.filePath(test));
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QString src = QString(f.readAll());

    ProcessorHandler::selectProcessor(ProcessorID::RV32_3S, {});
    const auto program = ProcessorHandler::getAssembler()->assembleRaw(src);
    QVERIFY2(program.errors.size() == 0, test.toStdString().c_str());
    bool stop = false;
    bool ok = true;
    ProcessorHandler::getProcessorNonConst()->trapHandler = [&] {
      auto *p = ProcessorHandler::getProcessor();
      if (p->getRegister(RVISA::GPR, 17) == RVABI::Exit2) {
        ok = p->getRegister(RVISA::GPR, 10) == 42;
        stop = true;
      } else {
        ProcessorHandler::getSyscallManagerNonConst().execute(
            p->getRegister(RVISA::GPR, 17));
      }
    };
    ProcessorHandler::get()->loadProgram(
        std::make_shared<Program>(program.program));
    RipesSettings::getObserver(RIPES_GLOBALSIGNAL_REQRESET)->trigger();
    unsigned cycles = 0;
    while (!stop && cycles++ < 10000)
      ProcessorHandler::getProcessorNonConst()->clock();
    ProcessorHandler::getProcessorNonConst()->trapHandler = [] {};
    QVERIFY2(stop, (test + ": did not finish").toStdString().c_str());
    QVERIFY2(ok, (test + ": failed (gp=" +
                  QString::number(ProcessorHandler::getProcessor()->getRegister(
                      RVISA::GPR, 3)) +
                  ")")
                     .toStdString()
                     .c_str());
  }
}

QTEST_GUILESS_MAIN(tst_rv3s)
#include "tst_rv3s.moc"
