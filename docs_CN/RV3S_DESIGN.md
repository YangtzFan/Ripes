# RV3S 三级流水线模拟器开发项目设计文档

本文介绍当前仓库中 RV3S 模型的代码组织与实现原理，以实际源码为准。模型采用 **取指（F）→执行（E）→写回（W）** 的三级顺序流水线，借鉴 riscv-mini 的微架构组织方式。

## 第一章 整体结构

### 1.1 新增模型环境适配

在 Ripes 中新增处理器模型，首先需要让构建系统编译它、让模型注册表能够创建它，并为界面提供对应的布局资源，环境需要新增或修改的代码如下：

- **新增模型源码目录 `src/processors/RISC-V/rv3s/`**：在 `rv3s.h` 中定义处理器类，继承 `RipesVSRTLProcessor`，建立数据通路，并实现各流水级状态、寄存器与内存访问、时钟推进等接口；流水寄存器、冒险控制及专用组件分别放在其他头文件中。这里实现的是处理器本身，而不是重新编写汇编器或用户界面。
- **修改 `src/processors/CMakeLists.txt`**：加入 `create_vsrtl_processor(RISC-V rv3s)`，将模型目录纳入构建，配置其 VSRTL 和公共 RISC-V 组件依赖。仅创建源码目录，并不会自动生成模型的构建目标。
- **修改 `src/processorregistry.h`**：在 `ProcessorID` 枚举中增加 `RV32_3S`，为新模型提供唯一标识，供处理器选择及测试代码使用。
- **修改 `src/processorregistry.cpp`**：包含模型头文件，通过 `ProcInfo<vsrtl::core::RV3S<uint32_t>>` 和 `addProcessor()` 注册模型，配置显示名称、模型说明、布局资源、流水级显示位置及默认寄存器初值。注册后，框架才能根据模型标识创建对应处理器。
- **新增 `src/processors/RISC-V/rv3s/rv3s_layout.json`**：为可视化数据通路定义组件位置和显示属性。布局中的组件名需要与 C++ 模型中的实例名对应；布局文件本身不建立硬件连线。
- **修改 `src/processors/layouts.qrc`**：加入 `RISC-V/rv3s/rv3s_layout.json`，把布局打包为 Qt 资源，使注册信息中的 `:/layouts/RISC-V/rv3s/rv3s_layout.json` 路径能够被加载。
- **接入 `test/` 下的测试代码**：为新模型增加指令测试、模型差分比较及必要的专属检查。当前 RV3S 使用独立的 `test/tst_rv3s.cpp`，并在 `test/CMakeLists.txt` 中通过 `create_qtest(tst_rv3s)` 注册；后续若复用 `tst_riscv.cpp` 等已有入口则在对应测试类中增加模型测试函数。

### 1.2 模型源代码分工

模型主体位于 `src/processors/RISC-V/rv3s/`：

- **`rv3s.h`：顶层处理器与数据通路连接。** 定义 `RV3S` 处理器类，实例化取指、译码、运算、访存和写回所需的组件，并连接各级数据与控制信号；同时实现 Ripes 所需的流水级状态、寄存器与内存访问、退休计数、复位及反向执行等接口。
- **`rv3s_hazard.h`：冒险与流水线推进控制。** 定义 `RV3SHazardUnit`，根据 load 和分支跳转产生 PC 来源选择及 F/E 清零信号；ECALL 在 W 级处理，不再由冒险单元等待前序写回。
- **`rv3s_bypass.h`：数据旁路组件。** 定义 W 级 ALU 结果到 E 级的旁路组件 `RV3SBypass`；PC 来源枚举 `RV3SPcSrc` 定义在 `rv3s.h` 中。
- **`rv3s_layout.json`：数据通路可视化布局。** 配置组件在界面中的位置、方向及显示属性，按组件名与顶层模型对应。

## 第二章 三级流水线

### 2.1 F 级取指

RV3S 使用“**地址寄存器 + 异步指令 ROM**”模拟 riscv-mini 在 I-Cache 命中、无等待时的取指推进。两者的硬件结构和请求接口不同，但可以形成相同的周期级指令流。

信号实际对应关系：

| riscv-mini | RV3S | 作用 |
| --- | --- | --- |
| `next_pc` | `pc_select->out` | 组合逻辑选出的下一取指地址 |
| `pc` | `next_pc_reg->out` | 当前 F 级指令对应地址 |
| `fe_reg.pc` | `pc->out` | E 级指令地址 |
| `fe_reg.inst` | `fe_reg->instr_out` | E 级指令 |

**riscv-mini：同步读取与地址记录并行**：`next_pc` 一路送到 I-Cache 请求端，另一路作为 `pc` 寄存器的输入。同一个时钟沿，Cache 接收请求地址，`pc` 保存该地址；时钟沿后，同步读出的指令与更新后的 `pc` 对齐，再在下一个时钟沿一起进入 F/E。

**RV3S：先寄存地址，再异步读取**：`pc_select` 的输出在时钟沿进入 `next_pc_reg`，随后电路传播使 ROM 根据这个新地址输出指令。下一个时钟沿，ROM 输出进入 `fe_reg`，对应地址进入并列的 `pc` 组件。也就是说，地址寄存器和异步 ROM 共同模拟同步取指效果，并不是在同步读之外额外增加一拍。

```text
riscv-mini：下一地址 ─┬→ 同步 ICache 读取 → 返回指令 ─→ F/E 指令
                      └→ pc 寄存器 ─────→ 对应地址 ─→ F/E PC

RV3S：下一地址 → next_pc_reg ─┬→ 异步 ROM ────→ F/E 指令
                              └→ 对应地址 ────→ F/E PC
```

### 2.2 E 级执行

### 2.3 W 级写回

### 2.4 数据旁路转发

若相邻两条指令存在数据依赖，前一条指令处于 W 级，后一条指令已经进入 E 级，但前一条指令的结果尚未在本周期结束的时钟沿写入寄存器文件，因此需要把 W 级已保存的结果送到 E 级。

riscv-mini 的寄存器文件没有在内部设置读端口数据旁路，而是在数据通路中通过两个 `Mux` 在寄存器读出值与流水寄存器待写入值之间选择。RV3S 沿用这一方式，将选择逻辑封装为 `src/processors/RISC-V/rv3s/rv3s_bypass.h` 中的 `RV3SBypass<XLEN>` 实例化为 `bypass1` 和 `bypass2` 用于处理 E 级的 `rs1` 和 `rs2`，连接到 ALU 操作数选择器的寄存器输入端，而寄存器文件不开启读端口数据旁路，设置 `readBypass=false`。

| 端口 | 方向与位宽 | `bypassX` 的连接（X=1,2） | 功能 |
| --- | --- | --- | --- |
| `rs_idx` | 输入 5 位 | `decode->rX_reg_idx` | E 级源寄存器编号 |
| `rf_val` | 输入 XLEN 位 | `registerFile->rX_out` | 寄存器文件读出值 |
| `w_idx` | 输入 5 位 | `ew_reg->wr_reg_idx_out` | W 级目的寄存器编号 |
| `w_valid` | 输入 1 位 | `ew_reg->valid_out` | W 级指令是否有效 |
| `w_wen` | 输入 1 位 | `ew_reg->reg_do_write_out` | W 级指令是否写使能 |
| `w_src` | 输入 `RegWrSrc` 枚举 | `ew_reg->reg_wr_src_ctrl_out` | 仅 ALU 结果允许旁路 |
| `w_alu` | 输入 XLEN 位 | `ew_reg->alures_out` | W 级保存的 ALU 结果，旁路数据来源 |
| `out` | 输出 XLEN 位 | 旁路选择后的 `rsX` 值 | 向 ALU 输出选择后的数据 |

当同时满足以下条件，就会选择 W 级 ALU 结果：

- E 级源寄存器编号 `rs_idx` 不为 0，保证读取 `x0` 不会被旁路覆盖；
- W 级指令有效，即 `w_valid=1`；
- W 级指令需要写寄存器，即 `w_wen=1`；
- W 级目的寄存器编号 `w_idx` 等于 E 级源寄存器编号 `rs_idx`；
- W 级写回来源 `w_src` 为 `RegWrSrc::ALURES`。

`bypass1->out` 和 `bypass2->out` 连接到 `branch` 用于进行分支比较。`bypass2->out` 还单独连接到 `ew_reg->r2_in`，用于保存 store 待写入内存的数据。

### 2.5 数据冒险与 PC 更新

RV3S 在 E 级读取操作数执行运算，在 W 级完成写回，如果上一条指令是 load，此时需要到 W 级才能获取到数据。若下一条指令与其相关，此时来不及旁路转发，触发 load-use 冒险。RV32S 在 E 级插入一个气泡，等待 load 指令执行完毕，再让后续指令进入 E 级。若发生分支跳转重定向，还需清除 F 级上的错误指令。

冒险控制模块 `hz` 由定义在 `rv3s_hazard.h` 中的类 `RV3SHazardUnit` 实例化，纯组合逻辑实现，其模块端口定义如下：

- **`ex_mem_read`（输入 1 位）**：是否出现 load-use 冒险，用于在 E 级插入气泡。
- **`controlflow`（输入 1 位）**：是否发生分支或跳转，用于重定向 PC 并冲刷 F 级。
- **`pcSel`（输出 `RV3SPcSrc` 枚举）**：`next_pc_reg` 输入选择。
- **`feClear`（输出 1 位）**：是否清空 F/E 寄存器，不让 F 级指令进入后续，即在 E 级插入气泡。

`pcSel` 输出行为

- 正常情况下选择 `PC4`，流水线正常推进；
- E 级为 load 时选择 `HOLD`；
- 发生分支或跳转重定向时选择 `ALU`。

`feClear` 输出行为

- 正常情况下输出 0，流水线正常推进；
- E 级为 load 时清空 F/E，即在 E 级插入气泡；
- 发生分支或跳转重定向时清空 F/E，即在 E 级插入气泡。

需要注意的是，只要 E 级是 load 指令，riscv-mini 就会在 E 级插入气泡并停止更新 PC，而并不考虑是否确实存在数据冒险，这是一种简化设计，RV3S 也采用这种结构。

load-use 冒险和分支跳转两个条件互斥，不会出现同时有效的情况，因此这里无需考虑优先级的问题。

## 第三章 流水线功能组件

### 3.1 流水寄存器

RV3S 复用 Ripes 已有的寄存器组件，在时钟沿同步保存各级数据及其控制信息。

| 组件 | 复用模型 | 保存内容 |
| --- | --- | --- |
| `next_pc_reg` | VSRTL 的 `RegisterClEn<XLEN>` | 当前 F 级取指地址 |
| `pc` | VSRTL 的 `RegisterClEn<XLEN>` | 当前 E 级指令的 PC |
| `fe_reg` | `rv5s_no_fw_hz` 中的 `IFID<XLEN>` | F 级传入的指令和有效位 |
| `ew_reg` | `rv5s_no_fw_hz` 中的 `EXMEM<XLEN>` | E 级传入的 PC、ALU 结果、store 数据、访存与寄存器写回控制及有效位 |
| `ew_opcode_reg` | VSRTL 的 `RegisterClEn<enumBitWidth<RVInstr>()>` | W 级系统调用检查所需的 opcode |

`pc` 与 `fe_reg` 并列构成 F/E 边界，使 E 级 PC 可以在数据通路图中独立显示。`IFID` 中未使用的 PC、PC+4 输入接零。`EXMEM` 中未使用的 PC+4 输入也接零，跳转写回地址由 W 级根据保存的 PC 加 4 得到。

`EXMEM` 没有 opcode 字段，因此使用并列的标准寄存器 `ew_opcode_reg` 补充保存，与 `ew_reg` 同步使能和清零，保证系统调用译码结果与 W 级指令对应。

上述寄存器的使能端均固定为 1，每个时钟沿更新。F/E 边界的 `pc` 和 `fe_reg` 在 load 冒险、分支跳转或退出系统调用时同步清零，形成气泡；E/W 边界的 `ew_reg` 和 `ew_opcode_reg` 仅在退出系统调用时清零，丢弃年轻指令。寄存器的状态保存、复位和反向执行由已有模型提供。

### 3.2 指令与控制信号译码

RV3S 在 E 级通过 `decode` 和 `control` 两个组合逻辑模块完成译码。`decode` 将 32 位指令转换为具体指令类型并提取指令字段，`control` 再根据指令类型生成数据通路所需的控制信号。

`decode` 复用 `src/processors/RISC-V/rv_decode.h` 中的 `Decode<XLEN>`，RV3S 中实例化为 `Decode<32>`。输入来自 F/E 寄存器保存的指令，输出连接如下：

| 端口 | 方向与位宽 | RV3S 中的连接 | 功能 |
| ---- | ---------- | ------------- | ---- |
| `instr` | 输入 32 位 | 接 `fe_reg->instr_out` | 输入 32 位指令 |
| `opcode` | 输出 `RVInstr` 枚举 | 接 `control->opcode`、`immediate->opcode` 和 `ew_opcode_reg->in` | 指令译码结果 |
| `r1_reg_idx` | 输出 5 位 | 接 `registerFile->r1_addr` 和 `bypass1->rs_idx` | `rs1` 字段 |
| `r2_reg_idx` | 输出 5 位 | 接 `registerFile->r2_addr` 和 `bypass2->rs_idx` | `rs2` 字段 |
| `wr_reg_idx` | 输出 5 位 | 接 `ew_reg->wr_reg_idx_in` | `rd` 字段 |

`control` 复用 `src/processors/RISC-V/rv_control.h` 中的 `Control`，输入 `decode->opcode` 译码结果，其内通过各个 `do_*_ctrl()` 函数将指令类型映射为控制信号。输入端口 `opcode` 为 `RVInstr` 枚举，输出端口如下：

| 端口 | 方向与位宽 | RV3S 中的连接 | 功能 |
| --- | --- | --- | --- |
| `opcode` | 输入 `RVInstr` 枚举 | 接 `decode->opcode` | 指令译码结果 |
| `alu_op1_ctrl` | 输出 `AluSrc1` 枚举 | 接 `alu_op1_src->select` | ALU 第一操作数选择信号 |
| `alu_op2_ctrl` | 输出 `AluSrc2` 枚举 | 接 `alu_op2_src->select` | ALU 第二操作数选择信号 |
| `alu_ctrl` | 输出 `ALUOp` 枚举 | 接 `alu->ctrl` | ALU 运算类型 |
| `comp_ctrl` | 输出 `CompOp` 枚举 | 接 `branch->comp_op` | 分支比较条件 |
| `do_branch` | 输出 1 位 | 接 `br_and`，与 `branch->res` 相与 | 是否是条件分支指令 |
| `do_jump` | 输出 1 位 | 接 `controlflow_or` | 是否是 `JAL`、`JALR` |
| `reg_do_write_ctrl` | 输出 1 位 | `ew_reg->reg_do_write_in` | 是否在 W 级写寄存器 |
| `reg_wr_src_ctrl` | 输出 `RegWrSrc` 枚举 | `ew_reg->reg_wr_src_ctrl_in` | 写回数据来源是 ALU 结果、load 数据还是 `PC+4` |
| `mem_do_read_ctrl` | 输出 1 位 | 接 `ew_reg->mem_do_read_in` 和 `hz->ex_mem_read` | 是否是 load 指令 |
| `mem_do_write_ctrl` | 输出 1 位 | `ew_reg->mem_do_write_in` | 是否在 W 级写 `data_mem` |
| `mem_ctrl` | 输出 `MemOp` 枚举 | `ew_reg->mem_op_in` | 访问 `data_mem` 的宽度和符号扩展方式 |

**控制信号与流水级对齐。** ALU、分支比较和跳转控制在 E 级直接使用；寄存器写使能、写回来源及访存控制则与目的寄存器编号、ALU 结果一起进入 `ew_reg`，在下一周期控制同一条指令的 W 级操作。例如，E 级正在执行 `ADD` 时，W 级仍可能在执行上一条 `LW`，因此 W 级必须使用 E/W 寄存器保存的控制信号。

以 `lw x5, 8(x6)` 为例，`decode` 输出 `RVInstr::LW`、`rs1=6`、`rs2=0` 和 `rd=5`；`control` 选择寄存器值与立即数作为 ALU 输入，执行加法计算地址，同时输出 `mem_do_read_ctrl=1`、`mem_ctrl=MemOp::LW`、`reg_do_write_ctrl=1` 和 `reg_wr_src_ctrl=RegWrSrc::MEMREAD`。地址、目的寄存器编号及相应控制信号在时钟沿进入 E/W，随后由 W 级读取内存并写回 `x5`。

共享译码器将未识别的指令映射为 `RVInstr::NOP`；对应控制默认关闭寄存器写入、内存写入、分支和跳转。SYSTEM 主操作码则统一映射为 `RVInstr::ECALL`，由 `ew_opcode_reg` 将该类型传到 W 级，再交给 `EcallChecker` 处理，具体见第 5.1 节。这是当前 Ripes 模型的处理约定，不构成完整的特权指令和非法指令异常实现。

### 3.3 寄存器文件

RV3S 复用 `src/processors/RISC-V/rv_registerfile.h` 中的 `RegisterFile<XLEN, readBypass>`，在顶层实例化为 `RegisterFile<32, false>`，组件名为 `registerFile`。它提供 **32 个 32 位通用寄存器、两个异步读端口和一个同步写端口**：E 级同时读取 `rs1`、`rs2`，W 级将执行结果写回 `rd`，寄存器编号宽度为 5 位，禁止写入 `x0` 寄存器，且保证读 `x0` 永远得到 0。

| 端口 | 方向与位宽 | RV3S 中的连接与作用 |
| ---- | ---------- | ------------------- |
| `r1_addr` | 输入 5 位 | 接 `decode->r1_reg_idx`，选择 E 级源寄存器 `rs1` |
| `r2_addr` | 输入 5 位 | 接 `decode->r2_reg_idx`，选择 E 级源寄存器 `rs2` |
| `r1_out` | 输出 32 位 | 接 `bypass1->rf_val`，读出寄存器 `rs1` 的值 |
| `r2_out` | 输出 32 位 | 接 `bypass2->rf_val`，读出寄存器 `rs2` 的值 |
| `wr_addr` | 输入 5 位 | 接 `ew_reg->wr_reg_idx_out`，写入 W 级的寄存器 `rd`  |
| `data_in` | 输入 32 位 | 接 `reg_wr_src->out`，W 级的写回数据 |
| `wr_en` | 输入 1 位 | 接 `ew_reg->reg_do_write_out`，写入使能信号 |

实例化时指定参数 `readBypass=false` 表示不会在读写地址相同时把写数据 `data_in` 旁路到读端口。RV3S 参照 riscv-mini 专门设置 `bypass1`、`bypass2` 模块实现旁路转发。

### 3.4 立即数扩展

RV3S 复用 `src/processors/RISC-V/rv_immediate.h` 中的 `Immediate<XLEN>`，实例化为 `Immediate<32>`，组件名为 `immediate`，纯组合逻辑，在 E 级根据 `decode` 译码得到的指令类型提取、拼接和扩展立即数字段。

| 端口 | 方向与位宽 | RV3S 中的连接 | 功能 |
| ---- | ---------- | ------------- | ---- |
| `instr` | 输入 32 位 | 接 `fe_reg->instr_out` | 输入 32 位指令 |
| `opcode` | 输入 `RVInstr` 枚举 | 接 `decode->opcode` | 指令译码结果 |
| `imm` | 输出 32 位 | 接 `alu_op2_src` 的 `AluSrc2::IMM` 输入 | 输出扩展后的立即数 |

立即数生成方式如下：

- **I 型**
    - `ADDI`、`SLTI`、`SLTIU`、`XORI`、`ORI`、`ANDI`、load、`JALR`
    - 提取 `instr[31:20]`，然后符号扩展为 32 位
- **S 型**
    - `SB`、`SH`、`SW`
    - 拼接 `{instr[31:25], instr[11:7]}`，然后符号扩展为 32 位
- **B 型**
    - `BEQ`、`BNE`、`BLT`、`BGE`、`BLTU`、`BGEU`
    - 拼接 `{instr[31], instr[7], instr[30:25], instr[11:8], 1'b0}`，然后符号扩展为 32 位
- **U 型**
    - `LUI`、`AUIPC`
    - 保留 `instr[31:12]`，并将低 12 位清零，生成 32 位立即数
- **J 型**
    - `JAL`
    - 拼接 `{instr[31], instr[19:12], instr[20], instr[30:21], 0}`，然后符号扩展为 32 位
- **移位量**
    - `SLLI`、`SRLI`、`SRAI`
    - 提取 `instr[24:20]`，然后零扩展为 32 位。

不需要立即数的指令，默认输出 `0xDEADBEEF`。

### 3.5 算术逻辑单元

RV3S 复用 `src/processors/RISC-V/rv_alu.h` 中的 `ALU<XLEN>` 并实例化为 `ALU<32>`，组件名为 `alu`，纯组合逻辑，在 E 级根据操作码和两个操作数计算结果并保存至 E/W 流水寄存器，其 `opcode` 字段来自 `control` 的译码结果。

| 端口 | 方向与位宽 | RV3S 中的连接 | 功能 |
| --- | --- | --- | --- |
| `ctrl` | 输入 `ALUOp` 枚举 | `control->alu_ctrl` | 加减、逻辑、移位、比较等运算 |
| `op1` | 输入 32 位 | `alu_op1_src->out` | 提供第一个操作数 |
| `op2` | 输入 32 位 | `alu_op2_src->out` | 提供第二个操作数 |
| `res` | 输出 32 位 | 接 `ew_reg->alures_in` 和 `pc_select` 的 `ALU` 输入 | 输出运算结果 |

ALU 前设置两个 `MUX`：`alu_op1_src` 和 `alu_op2_src`，选择信号来自 `control` 的译码结果。第一个选择器在 `bypass1->out` 与 `pc->out` 之间选择，第二个选择器在 `bypass2->out` 与 `immediate->imm` 之间选择。

## 第五章 系统组件

### 5.1 系统调用指令

Ripes 中各模拟器均使用共享的 `EcallChecker` 类，RV3S 同样也使用此类实现系统调用相关功能。

Ripes 中的共享译码器 `Decode` 类将 SYSTEM 类指令（ECALL、EBREAK、MRET、CSR 读写等）统一映射为 `RVInstr::ECALL`，其代码定义在 `src/processors/RISC-V/rv_decode.h`。

Ripes 约定执行 ECALL 时将向模拟器请求服务，`a7` 指定服务编号，参数放在 `a0` 等寄存器中。RV3S 继续遵循这一约定执行。

RV3S 在 W 级触发宿主系统调用。此时前序指令已完成写回，因此读取 `a7` 和参数寄存器无需再由冒险单元插入等待。与 riscv-mini 的 W 级硬件异常处理不同，这里仍然调用 Ripes 的宿主服务，不进入特权陷阱处理程序。

`EcallChecker` 模块端口如下：

- **`opcode`（输入，`RVInstr` 枚举变量）**：接收 E/W 寄存器输出的 W 级译码结果，用于识别 ECALL。
- **`stallEcallHandling`（输入，1 位）**：RV3S 中固定接为 0，允许 W 级 ECALL 处理，不再连接冒险单元。
- **`dummy`（输出，1 位）**：用户可通过 `dummy` 函数自定义是否触发系统调用的逻辑，该函数的返回值将通过本端口传入模拟器，当前该函数恒定返回 0。
- **`syscallExit`（输出，1 位）**：表示宿主要求退出；RV3S 清空 F/E 和 E/W，并屏蔽 F、E 级有效性，防止年轻指令继续提交。

模块在确认当前为 ECALL、无需暂停且未处于回调处理过程中后，通过 `trapHandler` 将控制权交给 Ripes 环境。随后调用 `ProcessorHandler::syscallTrap()` 根据当前 ISA（即 RISC-V）读取服务编号寄存器（`a7`）选择服务，然后借助参数寄存器（`a0` 和 `a1`）完成相应服务。

当前 Ripes 的 RISC-V 系统调用管理器注册了以下 19 种服务。

| 类别 | 服务编号（`a7`） | 服务 | 功能 |
| --- | --- | --- | --- |
| 输出 | 1 | PrintInt | 打印有符号整数。 |
| 输出 | 2 | PrintFloat | 打印浮点数。 |
| 输出 | 4 | PrintStr | 打印字符串。 |
| 输出 | 11 | PrintChar | 打印字符。 |
| 输出 | 34 | PrintIntHex | 以十六进制打印整数。 |
| 输出 | 35 | PrintIntBinary | 以二进制打印整数。 |
| 输出 | 36 | PrintIntUnsigned | 打印无符号整数。 |
| 程序控制 | 10 | Exit | 以退出码 0 结束程序。 |
| 程序控制 | 93 | Exit2 | 以指定退出码结束程序。 |
| 内存管理 | 214 | brk | 调整堆边界并写入 `a0`。 |
| 文件与目录 | 17 | GetCWD | 获取当前工作目录并写入 `a0`。 |
| 文件与目录 | 57 | Close | 关闭文件。 |
| 文件与目录 | 62 | LSeek | 调整文件读写位置。 |
| 文件与目录 | 63 | Read | 从文件描述符读取数据并写入 `a0`。 |
| 文件与目录 | 64 | Write | 向文件描述符写入数据。 |
| 文件与目录 | 80 | FStat | 获取文件状态并写入 `a0`。 |
| 文件与目录 | 1024 | Open | 打开文件并将文件描述符写入 `a0`。 |
| 时间与计数 | 30 | TimeMs | 获取毫秒时间写入 `a0` 和 `a1`。 |
| 时间与计数 | 31 | Cycles | 获取模拟器周期计数写入 `a0` 和 `a1`。 |

## 第六章 验证自测程序

### 6.1 工作原理

### 6.2 测试内容
