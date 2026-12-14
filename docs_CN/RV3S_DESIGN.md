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
- **`rv3s_ew.h`：E/W 流水寄存器。** 定义 `RV3S_EW<XLEN>`，继承共享的 `EXMEM<XLEN>`，补充保存指令类型的 opcode 字段。
- **`rv3s_hazard.h`：冒险与流水线推进控制。** 定义 `RV3SHazardUnit`，根据 load 和分支跳转产生 PC 来源选择及 F/E 清零信号；ECALL 在 W 级处理，不再由冒险单元等待前序写回。
- **`rv3s_bypass.h`：数据旁路组件。** 定义 W 级 ALU 结果到 E 级的旁路组件 `RV3SBypass`；PC 来源枚举 `RV3SPcSrc` 定义在 `rv3s.h` 中。
- **`rv3s_layout.json`：数据通路可视化布局。** 配置组件在界面中的位置、方向及显示属性，按组件名与顶层模型对应。

### 1.3 整体数据通路结构

下图从左到右依次展示 RV3S 的取指（F）、执行（E）和写回（W）三级数据通路。

![数据通路地图](./rv3s_datapath.png)

## 第二章 三级流水线数据通路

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

E 级以 `fe_reg->instr_out` 为当前指令，以并列 PC 寄存器的 `pc->out` 为该指令地址，实现译码、寄存器读取、立即数扩展、ALU 运算和分支跳转判定。主要业务逻辑如下：

- **译码与控制生成**：`decode` 提取具体指令类型及 `rs1`、`rs2`、`rd` 编号，`control` 据此产生 ALU、分支、访存和寄存器写回控制信号；`immediate` 从同一条指令中提取并扩展立即数。
- **寄存器读取与旁路**：`registerFile` 异步读取两个源寄存器，`bypass1`、`bypass2` 再根据 W 级指令的目的寄存器及写回类型，选择寄存器读出值或 W 级 ALU 结果，得到实际使用的 `rs1`、`rs2` 值。
- **操作数选择与运算**：`alu_op1_src` 在旁路后的 `rs1` 和 E 级 PC 之间选择，`alu_op2_src` 在旁路后的 `rs2` 和立即数之间选择，随后由 `alu` 执行指定运算。普通运算生成待写回结果，load/store 生成有效地址，分支和跳转生成目标地址。
- **分支跳转判定**：`branch` 使用旁路后的两个源寄存器值进行比较，比较结果与 `control->do_branch` 相与，再与 `control->do_jump` 相或，形成 `controlflow`。若分支成立或执行无条件跳转，冒险单元选择 ALU 目标地址并清空 F/E，丢弃 F 级的顺序路径指令。

store 需要同时处理地址和待存数据：ALU 使用 `rs1 + imm` 计算地址，旁路后的 `rs2` 则直接送入 `ew_reg->r2_in`，不经过 ALU。因此，store 的第二个 ALU 操作数虽然选择立即数，仍然需要读取并可能旁路 `rs2`。

周期结束时，E 级将 PC、ALU 结果、store 数据、目的寄存器编号、有效位、访存和写回控制信号及具体指令类型一起保存到 `ew_reg`。E 级遇到 load 时，对下一周期的 E 级插入气泡，但当前 load 仍正常进入 W 级；发生分支跳转时，当前分支或跳转指令同样正常进入 W 级。

### 2.3 W 级写回

W 级使用 `ew_reg` 保存的数据和控制信号，完成数据存储器访问及寄存器写回。

**数据存储器访问**：`data_mem` 复用 `RVMemory<32, 32>`，异步读、同步写。`ew_reg->alures_out` 提供有效地址，`ew_reg->mem_op_out` 指定访问类型，`ew_reg->r2_out` 提供 store 数据，`ew_reg->mem_do_write_out` 控制内存写入。

- 对 load，存储器在本周期内读出数据，并按操作类型进行扩展：`LB`、`LH` 符号扩展为 32 位，`LBU`、`LHU` 零扩展为 32 位，`LW` 提供完整的 32 位结果。
- 对 store，根据 `SB`、`SH`、`SW` 分别在时钟沿写入数据的低 1、2、4 字节，不写通用寄存器。

**寄存器写回选择**：`reg_wr_src` 根据 `ew_reg->reg_wr_src_ctrl_out` 选择写回数据：

| 写回来源 | 数据输入 | 对应指令 |
| --- | --- | --- |
| `RegWrSrc::ALURES` | `ew_reg->alures_out` | 算术、逻辑、移位、比较、`LUI`、`AUIPC` 等 |
| `RegWrSrc::MEMREAD` | `data_mem->data_out` | load 指令 |
| `RegWrSrc::PC4` | `wb_pc_4->out` | `JAL`、`JALR` |

选择后的数据接到 `registerFile->data_in`，目的寄存器编号和写使能分别来自 `ew_reg->wr_reg_idx_out`、`ew_reg->reg_do_write_out`。在本周期结束的时钟沿，写使能有效且目的寄存器不是 `x0` 时，寄存器文件保存该值；与此同时，E/W 寄存器接收下一条指令的执行结果。对每条 load 插入的气泡，保证后续指令进入 E 级时，加载结果已写入寄存器文件。

**系统调用与流水线结束**：W 级通过 `ew_reg->opcode_out` 提供的指令类型触发 `EcallChecker`，此时前序指令已经完成写回。若宿主系统调用请求退出，则同步清空 F/E 和 E/W；opcode 随 E/W 的其他字段一起清空，丢弃年轻指令。有效且位于可执行地址的指令离开 W 级时计入退休指令数。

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

RV3S 在 E 级读取操作数，在 W 级完成写回。load 指令到 W 级才能读出数据，紧随其后的指令若依赖该结果，就会发生 load-use 冒险。为避免这一冒险，RV3S 在每条 load 进入 W 级时向 E 级插入一个气泡。分支或跳转导致 PC 重定向时，RV3S 还会丢弃 F 级已取出的顺序路径指令。

冒险控制模块 `hz` 由定义在 `rv3s_hazard.h` 中的类 `RV3SHazardUnit` 实例化，纯组合逻辑实现，其模块端口定义如下：

- **`ex_mem_read`（输入 1 位）** 表示 E 级当前指令是否为 load。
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

正常译码时，E 级的 load 与分支跳转重定向条件互斥。`pcSel` 的选择逻辑仍按 `HOLD > ALU > PC4` 的优先级执行。

## 第三章 流水线功能组件

### 3.1 流水寄存器

RV3S 复用 Ripes 已有的寄存器组件，在时钟沿同步保存各级数据及其控制信息。

| 组件 | 复用模型 | 保存内容 |
| --- | --- | --- |
| `next_pc_reg` | VSRTL 的 `RegisterClEn<XLEN>` | 当前 F 级取指地址 |
| `pc` | VSRTL 的 `RegisterClEn<XLEN>` | 当前 E 级指令的 PC |
| `fe_reg` | `rv5s_no_fw_hz` 中的 `IFID<XLEN>` | F 级传入的指令和有效位 |
| `ew_reg` | `rv3s_ew.h` 中的 `RV3S_EW<XLEN>`，继承 `rv5s_no_fw_hz` 的 `EXMEM<XLEN>` | E 级传入的 PC、ALU 结果、store 数据、访存与寄存器写回控制、有效位和 opcode |

`pc` 与 `fe_reg` 并列构成 F/E 边界，使 E 级 PC 可以在数据通路图中独立显示。`IFID` 中未使用的 PC、PC+4 输入接零。`EXMEM` 中未使用的 PC+4 输入也接零，跳转写回地址由 W 级根据保存的 PC 加 4 得到。

共享的 `EXMEM` 没有 opcode 字段，因此在独立头文件 `rv3s_ew.h` 中通过继承定义 `RV3S_EW` 并补充这一字段。

上述寄存器的使能端均固定为 1，每个时钟沿更新。F/E 边界的 `pc` 和 `fe_reg` 在 load 冒险、分支跳转或退出系统调用时同步清零，形成气泡；E/W 边界的 `ew_reg` 仅在退出系统调用时清零，其 opcode 与其他字段共同使用 `ecallChecker->syscallExit` 清空信号，丢弃年轻指令。寄存器的状态保存、复位和反向执行仍由底层 VSRTL 寄存器提供。

### 3.2 指令与控制信号译码

RV3S 在 E 级通过 `decode` 和 `control` 两个组合逻辑模块完成译码。`decode` 将 32 位指令转换为具体指令类型并提取指令字段，`control` 再根据指令类型生成数据通路所需的控制信号。

`decode` 复用 `src/processors/RISC-V/rv_decode.h` 中的 `Decode<XLEN>`，RV3S 中实例化为 `Decode<32>`。输入来自 F/E 寄存器保存的指令，输出连接如下：

| 端口 | 方向与位宽 | RV3S 中的连接 | 功能 |
| ---- | ---------- | ------------- | ---- |
| `instr` | 输入 32 位 | 接 `fe_reg->instr_out` | 输入 32 位指令 |
| `opcode` | 输出 `RVInstr` 枚举 | 接 `control->opcode`、`immediate->opcode` 和 `ew_reg->opcode_in` | 指令译码结果 |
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

**控制信号与流水级对齐。** ALU、分支比较和跳转控制在 E 级直接使用；寄存器写使能、写回来源及访存控制则与目的寄存器编号、ALU 结果一起进入 `ew_reg`，在下一周期控制同一条指令的 W 级操作。例如，连续执行 `ADD` 和 `SUB` 时，E 级执行 `SUB` 的同时，W 级根据 E/W 寄存器中保存的控制信号将 `ADD` 的结果写回其目的寄存器。

以 `lw x5, 8(x6)` 为例，`decode` 输出 `RVInstr::LW`、`rs1=6`、`rs2=0` 和 `rd=5`；`control` 选择寄存器值与立即数作为 ALU 输入，执行加法计算地址，同时输出 `mem_do_read_ctrl=1`、`mem_ctrl=MemOp::LW`、`reg_do_write_ctrl=1` 和 `reg_wr_src_ctrl=RegWrSrc::MEMREAD`。地址、目的寄存器编号及相应控制信号在时钟沿进入 E/W，随后由 W 级读取内存并写回 `x5`。

共享译码器将未识别的指令映射为 `RVInstr::NOP`；对应控制默认关闭寄存器写入、内存写入、分支和跳转。SYSTEM 主操作码则统一映射为 `RVInstr::ECALL`。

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

RV3S 复用 `src/processors/RISC-V/rv_alu.h` 中的 `ALU<XLEN>` 并实例化为 `ALU<32>`，组件名为 `alu`，纯组合逻辑，在 E 级根据操作码和两个操作数计算结果并保存至 E/W 流水寄存器，其 `ctrl` 字段来自 `control` 的译码结果。

| 端口 | 方向与位宽 | RV3S 中的连接 | 功能 |
| --- | --- | --- | --- |
| `ctrl` | 输入 `ALUOp` 枚举 | `control->alu_ctrl` | 加减、逻辑、移位、比较等运算 |
| `op1` | 输入 32 位 | `alu_op1_src->out` | 提供第一个操作数 |
| `op2` | 输入 32 位 | `alu_op2_src->out` | 提供第二个操作数 |
| `res` | 输出 32 位 | 接 `ew_reg->alures_in` 和 `pc_select` 的 `ALU` 输入 | 输出运算结果 |

ALU 前设置两个 `MUX`：`alu_op1_src` 和 `alu_op2_src`，选择信号来自 `control` 的译码结果。第一个选择器在 `bypass1->out` 与 `pc->out` 之间选择，第二个选择器在 `bypass2->out` 与 `immediate->imm` 之间选择。

## 第四章 验证自测程序

### 4.1 系统调用指令

Ripes 中各模拟器均使用共享的 `EcallChecker` 类，RV3S 同样也使用此类实现系统调用相关功能。

Ripes 中的共享译码器 `Decode` 类将 SYSTEM 类指令（ECALL、EBREAK、MRET、CSR 读写等）统一映射为 `RVInstr::ECALL`，其代码定义在 `src/processors/RISC-V/rv_decode.h`。

Ripes 约定执行 ECALL 时将向模拟器请求服务，`a7` 指定服务编号，参数放在 `a0` 等寄存器中。RV3S 继续遵循这一约定执行。

RV3S 在 W 级触发宿主系统调用。此时前序指令已完成写回，因此读取 `a7` 和参数寄存器无需再由冒险单元插入等待。与 riscv-mini 的 W 级硬件异常处理不同，这里仍然调用 Ripes 的宿主服务，不进入特权陷阱处理程序。

`EcallChecker` 模块端口如下：

- **`opcode`（输入，`RVInstr` 枚举变量）**：接 `ew_reg->opcode_out`，接收 E/W 寄存器保存的 W 级译码结果，用于识别 ECALL。
- **`stallEcallHandling`（输入，1 位）**：RV3S 中固定接为 0，允许 W 级 ECALL 处理，不再连接冒险单元。
- **`dummy`（输出，1 位）** 在组合逻辑求值时检查系统调用的触发条件，满足条件时调用已注册的回调。该端口的输出值恒为 0。
- **`syscallExit`（输出，1 位）**：表示宿主要求退出；RV3S 清空 F/E 和 E/W，并屏蔽 F、E 级有效性，防止年轻指令继续提交。

模块在确认当前为 ECALL、无需暂停且未处于回调处理过程中后，调用顶层注册的 `m_syscallCallback`，再进入 `handleSyscall()`。该函数检查 `ew_reg->valid_out`、`ew_reg->opcode_out` 和 `ew_reg->pc_out`，只允许有效且位于可执行地址的 W 级 ECALL 通过 `trapHandler` 将控制权交给 Ripes 环境；同时用 `m_lastSyscallCycle` 防止同一周期重复调用，用 `m_reversing` 屏蔽反向执行中的回调。`clockProcessor()` 在推进时钟前也会调用该函数，使反向执行恢复的 W 级 ECALL 能在恢复前进时重放。

宿主服务入口 `ProcessorHandler::syscallTrap()` 根据当前 ISA（即 RISC-V）读取服务编号寄存器（`a7`）选择服务，然后借助参数寄存器（`a0` 和 `a1`）完成相应服务。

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

### 4.2 工作原理

自测程序位于 `test/tst_rv3s.cpp`，使用 QtTest 框架，通过 `test/CMakeLists.txt` 中的 `create_qtest(tst_rv3s)` 构建为独立测试程序。测试范围为 RV32I。

两类源程序都先经共享汇编器 `assembleRaw()` 转换为包含机器码和数据段的 `Program`，再通过 `ProcessorHandler::get()->loadProgram()` 加载到模拟器，而不是直接加载预编译的机器码文件。其中，字符串用例用于差分或专项检查，文件用例另行执行并检查成功退出标记。

使用 Ripes 自带的单周期模型 `ProcessorID::RV32_SS` 在指令退休的时刻进行差分比较，即使 RV3S 会插入气泡，但指令的退休顺序和退休后的寄存器状态仍应一致。

公共执行函数 `run()` 的处理过程如下：

1. 通过 `ProcessorHandler::selectProcessor()` 选择模型，使用共享汇编器 `assembleRaw()` 汇编测试源程序。
2. 安装宿主系统调用回调，加载程序并触发复位，使每次运行从模型初始化状态开始。
3. 逐周期推进处理器。时钟沿前，RV3S 在 `ew_reg->valid_out` 有效且 W 级 PC 位于可执行地址时记录该 PC，单周期参考模型在当前 PC 位于可执行地址时记录该 PC。时钟推进后，若本周期有指令退休，则记录全部 32 个通用寄存器的值。
4. 运行至 `finished()`，若达到 100000 个周期仍未结束则超时报错。

`Result` 保存待比较信息，`compareWithReference()` 比较具体内容，不匹配则报错。测试指令的源程序有两种来源：

- **测试代码内生成或直接编写的汇编字符串**：`tst_instructions_data()` 将指令名、操作数和立即数组合成 `QString` 汇编源程序，通过 `QTest::newRow()` 保存为测试数据行；`tst_instructions()` 使用 `QFETCH(QString, source)` 取出，再传给 `run()`。跳转、系统调用等专项用例则直接在对应测试函数中编写汇编字符串或原始指令编码。
- **仓库自带的汇编文件**：`tst_riscv_tests_rv32i()` 从 `test/riscv-tests/` 读取显式列出的 23 个 `.s` 文件，例如 `add.s`、`jalr.s`。目录通过 `test/CMakeLists.txt` 定义的 `RISCV32_TEST_DIR` 宏传入测试程序，文件内容由 `QFile::readAll()` 读取。

### 4.3 测试内容

**基础指令差分测试**：`tst_instructions_data()` 为当前覆盖的 38 条指令分别建立具名数据行，由 `tst_instructions()` 运行并与单周期模型比较。伪指令只用来准备操作数和地址，被测指令均显式写出，失败时可从 QtTest 输出定位到对应指令名。

| 类别 | 显式覆盖指令 | 主要检查内容 |
| --- | --- | --- |
| 寄存器运算 | `ADD SUB SLL SLT SLTU XOR SRL SRA OR AND` | 算术回绕、逻辑运算、符号与无符号比较、移位及相邻依赖 |
| 立即数运算 | `ADDI SLTI SLTIU XORI ORI ANDI SLLI SRLI SRAI` | 立即数边界、符号扩展、移位量及连续写同一目的寄存器 |
| 高位立即数与 PC 相对运算 | `LUI AUIPC` | 高位立即数生成、使用当前指令 PC 运算、结果供下一条指令使用 |
| 条件分支 | `BEQ BNE BLT BGE BLTU BGEU` | 成立与不成立、符号与无符号边界、错误路径冲刷 |
| 跳转 | `JAL JALR` | 目标地址、返回地址、`rd=x0` 和跳转后的顺序执行 |
| 加载 | `LB LBU LH LHU LW` | 符号或零扩展、不同访问宽度、负偏移、load 后立即使用结果 |
| 存储 | `SB SH SW` | 写入宽度、低位数据截取、相邻字节保持、负偏移和 store 数据旁路 |
| 系统调用 | `ECALL` | 无宿主 I/O 副作用条件下的调用次数与退休状态 |

运算输入包含 `0`、`1`、`-1`、最大有符号正数 `0x7fffffff`、最小有符号负数 `0x80000000`、交错位 `0x55555555` / `0xaaaaaaaa` 及全 1 等固定值。普通立即数覆盖 `-2048` 至 `2047` 的边界，立即数移位量覆盖 `0、1、15、31`，寄存器移位还包含大于 31 的操作数，用于检查实际移位量的截取。用例同时包含源/目的寄存器重叠和向 `x0` 写入的情形。

**流水线与系统调用专项测试**：除逐条指令数据行外，还设置组合用例和以下独立测试函数

| 测试入口 | 检查内容 |
| --- | --- |
| `tst_instructions()` 中的 `backward-loop`、`load-store-hazards` 数据行 | 向后分支循环，以及 load→运算、load→store、load→分支、load→地址计算等依赖；组合验证等待、旁路和重定向 |
| `tst_jal_jalr_link()` | `JAL/JALR` 返回地址及目标正确；被冲刷指令不写回，`x0` 保持为零，跳转后继续正确取指 |
| `tst_link_under_stall()` | load 气泡之后的 `JAL`、使用 load 结果作为目标的 `JALR`，以及 W 级处理 ECALL 后的跳转；检查返回地址及后续使用 |
| `tst_system_decode()` | 用 ECALL、EBREAK、MRET、CSRRW 原始编码检查共享 SYSTEM 译码约定，与参考模型比较回调次数和退休状态 |
| `tst_ecall_writeback()` | 回调确实发生于有效 W 级 ECALL，前序参数已提交，`stallEcallHandling=0`；紧随其后的 ALU、store、load、分支能够使用宿主更新的寄存器或内存；退出时丢弃年轻的寄存器写入、store、跳转和 ECALL |
| `tst_ecall_propagation()` | 同一 W 级 ECALL 的重复组合传播不重复调用服务；反向执行本身不调用服务，恢复前进时可重放；流水线排空时，非可执行数据中的 SYSTEM 编码不会误触发服务 |
| `tst_riscv_tests_rv32i()` | 运行显式列出的 23 个仓库附带汇编程序，通过成功退出标记检查结果 |

系统调用专项中的自定义服务编号只用于驱动测试回调，并不表示第 4.1 节实际宿主服务的实现。例如，回调可直接修改 `a0`，随后检查紧邻的 `addi` 是否使用了新的返回值。

### 4.4 构建与运行自测程序

两个平台均需 Git、Python 3 和 Qt 6.8 及以上版本（含 Core、Widgets、Svg、Charts 和 Test）。按下文安装工具后，在仓库根目录执行一次 `git submodule update --init --recursive` 初始化子模块，再运行对应的自测脚本。

#### Windows

安装 Git 和 Python 3 并加入 `PATH`。在 Visual Studio 2022 安装器中勾选“使用 C++ 的桌面开发”，确认包含 MSVC v143、Windows SDK 和 C++ CMake 工具。用 Qt 在线安装器选择 Qt 6.9.3 的 MSVC 2022 64-bit 套件及 Qt Charts。

在 PowerShell 中执行以下命令，将 `-QtRoot` 的值改为实际的 Qt 套件目录。

```powershell
.\docs_CN\run-rv3s-regression.ps1 -QtRoot 'D:\Qt\6.9.3\msvc2022_64'
```

脚本在 `.agents-work\win-rv3s` 中构建 Release 版，测试日志保存在该目录的 `rv3s-test.txt` 中。

#### Linux

以 Ubuntu 22.04 x64 为例，先安装编译工具和依赖。

```bash
sudo apt-get update
sudo apt-get install build-essential git python3 cmake libgl1-mesa-dev libegl1-mesa-dev libxkbcommon-x11-0 libxcb-cursor0
```

用 Qt 在线安装器选择 Qt 6.9.3 的桌面 GCC 64-bit 套件及 Qt Charts。按实际安装位置设置 Qt 路径，再运行脚本。默认构建目录为 `build-linux-rebuild`。

```bash
export CMAKE_PREFIX_PATH="$HOME/Qt/6.9.3/gcc_64"
bash docs_CN/run-rv3s-regression.sh
```

两个脚本都会启用 `RIPES_BUILD_TESTS=ON`，编译并运行 `tst_rv3s`。首次构建可能需要联网下载依赖。修改代码后重新运行脚本即可增量构建。测试通过时，终端末尾的 `Totals` 行显示 `0 failed`，脚本返回 0。
