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

### 2.5 数据冒险与 PC 更新

RV3S 在 E 级读取操作数执行运算，在 W 级完成写回，如果上一条指令是 load，此时需要到 W 级才能获取到数据。若下一条指令与其相关，此时来不及通过数据旁路进行转发，将会触发 load-use 冒险。RV32S 在 E 级插入一个气泡，等待 load 指令执行完毕，再让后续指令进入 E 级。

冒险控制模块 `hz` 由定义在 `rv3s_hazard.h` 中的类 `RV3SHazardUnit` 实例化，纯组合逻辑实现，其模块端口定义如下：

- **`ex_mem_read`（输入，1 位）**：是否出现 load-use 冒险，用于在 E 级插入气泡。
- **`controlflow`（输入，1 位）**：是否发生分支或跳转，用于重定向 PC 并冲刷 F 级。
- **`pcSel`（输出，`RV3SPcSrc` 枚举）**：`next_pc_reg` 输入选择。
- **`feClear`（输出，1 位）**：是否清空 F/E 寄存器，不让 F 级指令进入后续，即在 E 级插入气泡。

`pcSel` 输出行为

- 正常情况下选择 `PC4`，流水线正常推进；
- E 级遇到 load 时选择 `HOLD`；
- 发生分支或跳转重定向时选择 `ALU`。

`feClear` 输出行为

- 正常情况下输出 0，流水线正常推进；
- E 级遇到 load 时清空 F/E，但允许 E 级的 load 进入 W 级；
- 发生分支或跳转重定向时清空 F/E。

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

### 3.3 寄存器文件

### 3.4 立即数扩展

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
