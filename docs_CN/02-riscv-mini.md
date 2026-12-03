# riscv-mini 处理器微架构

## 第一章 整体结构

riscv-mini 是一个 **32 位、单发射、顺序执行的三级流水处理器**，实现了 RV32I 基础整数指令，并包含 CSR 和异常处理相关逻辑。核外有独立的指令缓存和数据缓存，两者共享一个外部存储器接口。

### 1.1 SoC 实例化结构

`Core` 负责执行指令，`Tile` 将 Core、两路 Cache 和访存仲裁器组合成完整的顶层模块。

```mermaid
flowchart TB
    subgraph Tile["Tile：SoC 顶层"]
        subgraph Core["Core：处理器核"]
            CTRL["Control：译码与控制"]
            DP["Datapath：流水线与数据通路"]
            DP -->|执行级指令| CTRL
            CTRL -->|控制信号| DP
        end
        IC["I-Cache"]
        DC["D-Cache"]
        ARB["MemArbiter"]
        DP <-->|取指| IC
        DP <-->|数据读写| DC
        IC <--> ARB
        DC <--> ARB
    end
    ARB <-->|NASTI 接口| MEM["外部存储器"]
    HOST["Host 环境"] <--> DP
```

程序中的指令和数据最终都存放在外部存储器中。执行时，Core 通过 I-Cache 取得指令，通过 D-Cache 读写程序数据。两路 Cache 命中时，可以直接向核心提供服务；需要从外部装入缓存行或写回脏数据时，再通过 `MemArbiter` 使用外部总线。

顶层的 `nasti` 是带有读地址、读数据、写地址、写数据、写响应通道的接口；`host` 则连接核心中的 CSR 逻辑，提供 `fromhost` 和 `tohost`，供处理器与外部运行环境交换信息。

### 1.2 Core 实例化结构

`Core` 内部主要实例化两个模块：

- `Control`：对执行级的指令进行译码，生成控制信号，是组合译码逻辑。
    - 例如执行 `addi x3, x1, 8` 决定“第一个操作数选寄存器、第二个操作数选立即数、ALU 做加法、结果写回”。
- `Datapath`：根据控制信号选择操作数、完成计算、访问缓存并更新状态，流水寄存器、缓存等待造成的停顿、下一条 PC 的选择等均在这里实现。
    - 例如执行 `addi x3, x1, 8` 读取 `x1`、生成立即数 `8`、计算和，并最终写入 `x3`。

二者通过 `io` 端口连接。Core 包含 Control 和 Datapath，ICache 和 DCache 位于 Core 外部；箭头表示指令、控制信号与缓存请求和响应的方向：

```mermaid
flowchart TB
    IC["ICache"]
    subgraph CORE["Core"]
        DP["Datapath"]
        CT["Control"]
        DP -->|指令 inst| CT
        CT -->|控制信号| DP
    end
    DC["DCache"]
    DP -->|io.icache.req| IC
    IC -->|io.icache.resp| DP
    DP -->|io.dcache.req| DC
    DC -->|io.dcache.resp| DP
```

展开这两个模块得到下面的实例层次：

```text
Core
├── ctrl：Control
│   └── 组合译码逻辑：ListLookup + 指令控制表
└── dpath：Datapath
    ├── csr：CSR
    ├── regFile：RegFile
    ├── alu：AluArea
    ├── immGen：ImmGenWire
    └── brCond：BrCondArea
```

`Control` 内部没有子模块，而是用 `ListLookup(io.inst, Control.default, Control.map)` 将输入指令与译码表匹配，再把匹配结果分配给各个控制输出。

`Datapath` 实例化了五个子模块：

```scala
val csr = Module(new CSR(conf.xlen))
val regFile = Module(new RegFile(conf.xlen))
val alu = Module(conf.makeAlu(conf.xlen))
val immGen = Module(conf.makeImmGen(conf.xlen))
val brCond = Module(conf.makeBrCond(conf.xlen))
```

两路缓存通过 Core 的 `io.icache`、`io.dcache` 接口连接到 Datapath。

## 第二章 三级流水线

### 2.1 流水线整体结构

```mermaid
flowchart TB
    subgraph R1["取指级"]
        direction LR
        PC["PC"] --> F["Fetch"]
    end
    subgraph R2["执行级"]
        direction LR
        FE["fe_reg"] --> E["Execute"]
    end
    subgraph R3["写回级"]
        direction LR
        EW["ew_reg"] --> W["Writeback"]
    end
    R1 --> R2 --> R3
```

- **pc**：保存取指地址。下一地址通常按顺序加 4，也可以由分支、跳转或异常处理逻辑选择；流水线停顿时保持不变。PC 是 Datapath 内部的寄存器，属于取指逻辑，图中单独画出以突出地址来源。
- **Fetch**：访问 I-Cache，并选择后续取指地址。取得的指令及其 PC 通过 `fe_reg` 进入执行级。
- **Execute**：完成译码、寄存器读取、立即数生成和 ALU 运算，同时判断分支条件、发起数据访存请求。运算结果及相关信息通过 `ew_reg` 进入写回级。
- **Writeback**：处理 load 返回数据、访问 CSR 并处理异常，根据写回选择信号确定最终结果，在允许写回时更新目的寄存器。

| 流水寄存器 | 驱动级别  | 保存的主要信息 |
| ---------- | --------- | --- |
| `pc`       | Fetch     | 指令地址 |
| `fe_reg`   | Execute   | 指令 `inst` 及其地址 `pc` |
| `ew_reg`   | Writeback | 指令、PC、ALU 结果、CSR 输入数据 |

此外，访存类型、写回选择、写回使能、CSR 命令等控制信息，也由寄存器保存并随指令进入写回级。

以连续三条普通指令为例，假定缓存命中、没有冲刷和停顿，可以形成下面的重叠关系。

| 周期 | Fetch | Execute | Writeback |
| --- | --- | --- | --- |
| 1 | 指令 A | — | — |
| 2 | 指令 B | 指令 A | — |
| 3 | 指令 C | 指令 B | 指令 A |
| 4 | 指令 D | 指令 C | 指令 B |

### 2.2 PC 的更新

**初始化**

PC 的初始化由下面这条语句完成：

```scala
val pc = RegInit(Consts.PC_START.U(conf.xlen.W) - 4.U(conf.xlen.W))
```

当前配置中 `PC_START = 0x200`，所以复位 `pc` 为 `pc = 0x200 - 4 = 0x1FC`，这是因为使用的是 `next_pc`，这样处理器核才能把 `0x200` 发送给 I-Cache，因此 `0x200` 才是程序入口地址。

**PC 取值来源**

```mermaid
%%{init: {"flowchart": {"minNodeWidth": 0, "padding": 0}}}%%
flowchart LR
    PC_STALL((pc)) -->|"1"| MUX{"next_pc<br/>优先级 MUX"}
    EVEC["csr.io.evec"] -->|"2"| MUX
    EPC["csr.io.epc"] -->|"3"| MUX
    SUM["alu.io.sum"] --> CLEAR["清除 bit 0"]
    CLEAR -->|"4"| MUX
    PC_ZERO((pc)) -->|"5"| MUX
    PC_SEQ((pc)) --> ADD4["+ 4"]
    ADD4 -->|"默认"| MUX
    MUX --> IADDR["I-Cache<br/>请求地址"]
```

**下一地址的选择优先级**

`next_pc` 有以下五种可能取值。下表按选择优先级排列。多个条件同时成立时，以优先级较高者为准。`pc` 可由两种不同条件选中。

| P | 取值 | 选择条件 | 流水级 | 作用 |
| - | ---- | -------- | ------ | ---- |
| 1 | `pc` | `stall` | 全局 | Cache 等待期间保持 |
| 2 | `csr.io.evec` | `csr.io.expt` 拉高 | 写回级 | 转到异常入口 |
| 3 | `csr.io.epc` | `io.ctrl.pc_sel === PC_EPC` | 执行级 | 返回异常前保存的地址 |
| 4 | `alu.io.sum 清空最低位` | `io.ctrl.pc_sel === PC_ALU` 或 `brCond.io.taken` | 执行级 | 跳转或条件分支目标，清除最低位 |
| 5 | `pc` | `io.ctrl.pc_sel === PC_0` | 执行级 | 按指令控制要求保持 |
| 默认 | `pc + 4` | 以上条件均不成立 | 取指级 | 顺序取下一条指令 |

- **顺序执行**：普通算术指令和未成立的条件分支通常走这条路径。
- **条件分支**：`BrCond` 是比较源寄存器，输出 `brCond.io.taken`，分支成立时，ALU 传入执行级的 `fe_reg.pc` 和立即数，输出目标地址，并把已经取到的错误指令替换为 `NOP`。
- **无条件跳转**：`JAL` 的目标为 `fe_reg.pc + 立即数`，`JALR` 的目标为 `R[rs1] + 立即数`，`R[rs1]` 也可能来自旁路。
- **分支默认预测**：当分支不成立或为无条件跳转的指令时，仍继续连续取指令，因此这里是默认预测分支不跳转。
- **异常与返回**：异常信号来自写回级的 CSR，优先级高于较年轻的执行级指令所发起的跳转。`PC_EPC` 由当前实现的 `ERET` 指令选择，返回目标来自 `mepc`。
- **主动保持地址**：`PC_0` 的含义是“地址增量为零”，即保持 `pc`，主要是供 load、CSR 指令和 `FENCEI` 使用，同时配合插入 NOP。
- **`stall` 和 `PC_0`的区别**：`stall` 时取指请求拉低，`fe_reg` 保持，等待 Cache，不能继续正常推进。选择 `PC_0` 时虽然 PC 保持，但取指请求仍然有效，流水寄存器可以推进，然后替换指令为 NOP。

### 2.3 取指级逻辑

取指级负责把下一条指令的地址送给 I-Cache，并把返回的指令和当前地址一起送入执行级。

取指请求的地址使用 `next_pc`，这说明在正常顺序取值的情况下，I-Cache 的请求地址是 `pc + 4`。

**`started` 与启动周期**

```scala
val started = RegNext(reset.asBool)
```

`started` 保存上一拍的复位信号。因此复位刚刚异步释放时，它仍为真，直到下一个时钟沿采样到复位为 0 后才变为 0。这个信号用于在启动周期把 `inst` 替换为 `NOP`，防止把复位刚刚释放那一刻的错误指令送入流水线。

**I-Cache 访问与取指门控**

取指只读，因此 I-Cache 的写数据置零，字节写掩码也置零以表示读操作；取指请求的 `abort` 固定为假。`stall` 指 I-Cache 和 D-Cache 都没有响应。

```scala
val stall = !io.icache.resp.valid || !io.dcache.resp.valid
io.icache.req.bits.addr := next_pc
io.icache.req.bits.data := 0.U
io.icache.req.bits.mask := 0.U
io.icache.req.valid := !stall
io.icache.abort := false.B
```

I-Cache 返回的数据先经过取指门控的选择才进入流水线。当以下任一条件成立，传入流水线的指令改为 `NOP`：

- `started`：复位刚释放后的启动周期，避免把启动阶段尚未对应到有效请求的数据当作第一条指令

- `io.ctrl.inst_kill`：执行级指令要求暂停流水线，在此处插入气泡，例如跳转、load、CSR 指令、`FENCEI` 或 `ERET`

- `brCond.io.taken`：执行级条件分支成立，原顺序路径上取回的指令需要丢弃

- `csr.io.expt`：写回级检测到异常，异常入口优先

**写入取指-执行流水寄存器**

当没有停顿时，取指级把 `pc` 和经过门控的 `inst` 写入 `fe_reg`：

这里有一个容易混淆的时序关系：同一个时钟沿还会执行 `pc := next_pc`，这里 `fe_reg.pc := pc` 使用的是旧 `pc`。所以 `fe_reg` 是当前返回指令对应的地址，而 I-Cache 请求使用的是下一次取指地址 `next_pc`。

假定流水线连续且没有气泡，可以用连续顺序取指表示这个关系：

| `pc` | `next_pc` | 即将写入 `fe_reg.pc` | 即将写入 `fe_reg.inst` |
| ------- | ------- | ------- | -------------------- |
| `0x200` | `0x204` | `0x200` | `0x200` 处返回的指令 |
| `0x204` | `0x208` | `0x204` | `0x204` 处返回的指令 |
| `0x208` | `0x20C` | `0x208` | `0x208` 处返回的指令 |

**分支或跳转发生时的取指顺序**

分支和跳转的目标地址由执行级产生，而取指级已经可能沿顺序路径发起了下一次请求。因此处理过程分为两步：

1. 执行级让 `next_pc` 选择分支或跳转的目标地址。
2. 取指级把当前返回的指令改为 `NOP`。

### 2.4 执行级逻辑

执行级以流水寄存器 `fe_reg.inst` 和 `fe_reg.pc` 为输入。指令送到 `Control` 译码，`Datapath` 则依照控制信号读操作数完成运算，并把结果交给写回级。

**生成立即数和读取操作数**：`ImmGen` 生成对应指令类型的立即数，指令的 `rs1`、`rs2` 传入 `RegFile` 的两个读端口，若上一条指令的写入寄存器序号与当前源寄存器的序号相同，执行级会直接从写回级别的 `ew_reg.alu` 寄存器旁路该结果，避免读到尚未写回的旧值。

**ALU 输入输出**：ALU 左操作数在 `rs1` 与 `fe_reg.pc` 间选择，ALU 右操作数在 `rs2` 与立即数间选择，`alu_op` 是 ALU 的运算类型选择符，运算结果则从 `alu.io.out` 输出。

**数据访存请求**：对 load 和 store，执行级从 `alu.io.sum` 将计算出来的有效地址传入 D-Cache。store 指令将会根据 `SB`、`SH`、`SW` 分别生成相应掩码，load 设置掩码为零。

**写入执行-写回流水寄存器**：没有 `stall` 和异常时，则将当前指令、PC、`alu.io.out` 以及 CSR 输入值保存到 `ew_reg`，一些控制信号也同步锁存。

### 2.5 写回级逻辑

写回级使用 `ew_reg` 保存的指令、PC、ALU 结果和 CSR 输入值，以及锁存的控制信号，决定是否更新通用寄存器和 CSR。

**选择写回数据**

写回 `regWrite` 的数据在 `ew_reg.alu`、D-Cache 返回数据、`ew_reg.pc + 4` 和 `csr.io.out` 中选择。

对 load，D-Cache 返回对齐的 32 位数据字；写回级根据 `ew_reg.alu` 的低两位右移，取出目标字节或半字。`LB`、`LH` 做符号扩展，`LBU`、`LHU` 做零扩展，`LW` 使用整个数据字。`ld_type` 随执行级指令一起锁存，保证使用正确的载入类型。

**提交与异常**

目的寄存器编号取自 `ew_reg.inst(11, 7)`。只有 `wb_en && !stall && !csr.io.expt` 成立时，`RegFile` 才写入 `regWrite`。store、分支等不需要通用寄存器结果的指令，其 `wb_en` 为假。`stall` 使 `ew_reg` 和写回控制信息保持不变，并阻止 CSR 指令写入与异常状态更新。

CSR 同时检查非法指令、权限、地址对齐及 `ECALL`/`EBREAK` 等异常条件；发生异常时，通用寄存器写回被抑制，D-Cache 收到 `abort`，待流水线可推进时 PC 转向 `csr.io.evec`。

## 第三章 数据通路组件

### 3.1 立即数生成器

### 3.2 通用寄存器文件

### 3.3 算术逻辑单元

本仓库中有 2 个待选择的 ALU 元件：`AluSimple` 和 `AluArea`。

- `CoreConfig` 用 `makeAlu: Int => Alu` 指定 ALU 的构造方式，默认值是 `new AluSimple(_)`。

- 本项目的 `MiniConfig` 将 `xlen` 设为 32，并把 `makeAlu` 显式改为 `new AluArea(_)`；`Datapath` 再通过 `Module(conf.makeAlu(conf.xlen))` 实例化。

输入 `width` 位的 `A`、`B` 和 4 位的 `alu_op`，输出为 `width` 位的 `out`、`sum`，内部为组合逻辑。

| 操作码 | 名称 | 运算内容 |
| ------ | ---- | -------- |
| `ALU_ADD` (`0000`) | 加法 | `A + B` |
| `ALU_SUB` (`0001`) | 减法 | `A - B` |
| `ALU_AND` (`0010`) | 按位与 | `A & B` |
| `ALU_OR` (`0011`) | 按位或 | `A \| B` |
| `ALU_XOR` (`0100`) | 按位异或 | `A ^ B` |
| `ALU_SLT` (`0101`) | 有符号判小置1 | `if sign(A) < sign(B) 1 else 0` |
| `ALU_SLL` (`0110`) | 逻辑左移 | `A << B[4:0]` |
| `ALU_SLTU` (`0111`) | 无符号判小置1 | `if A < B 1 else 0` |
| `ALU_SRL` (`1000`) | 逻辑右移 | `A >> B[4:0]` 位 |
| `ALU_SRA` (`1001`) | 算术右移 | `sign(A) >> B[4:0]` 高位补符号位 |
| `ALU_COPY_A` (`1010`) | 复制 A | `out = A` |
| `ALU_COPY_B` (`1011`) | 复制 B | `out = B`（默认输出） |

另外，模块中还有辅助输出 `sum = A + (alu_op(0) ? -B : B)`，即按操作码最低位选择加或减。Datapath 用其计算跳转目标和访存地址。

`AluSimple` 给各种操作直接写出表达式，代码上更加简洁。`AluArea` 则充分复用了各种运算元件，可以节省面积。

### 3.4 控制模块译码逻辑

`Control` 模块负责执行级的 `fe_reg.inst` 32 位指令翻译成数据通路能使用的控制信号。`Control` 内没有寄存器。

**端口信号列表**

| 信号 | 位宽 | 功能 |
| --- | --- | --- |
| `pc_sel` | 2 | 下一 PC 来源：顺序地址、ALU、保持不变或异常返回 |
| `inst_kill` | 1 | 是否将即将进入执行级的指令替换为 `NOP` |
| `A_sel` | 1 | ALU 左操作数：`R[rs1]` 或 PC |
| `B_sel` | 1 | ALU 右操作数：`R[rs2]` 或立即数 |
| `imm_sel` | 3 | `ImmGen` 生成的立即数格式 |
| `alu_op` | 4 | ALU 运算类型 |
| `br_type` | 3 | 分支指令类型 |
| `st_type` | 2 | 存储指令类型 |
| `ld_type` | 3 | 载入指令类型 |
| `wb_sel` | 2 | 写回数据：ALU、载入数据、`PC+4` 和 CSR |
| `wb_en` | 1 | 是否写通用寄存器 |
| `csr_cmd` | 3 | CSR 相关操作 |
| `illegal` | 1 | 未识别的非法指令 |

**控制信号译码原理**

译码代码可以按“ → 控制字 → 输出端口”三步理解：

1. **定义指令**：在 `Instructions.scala` 模块中定义 `Instructions` 对象，用 `BitPat` 定义指令模式，`?` 表示该位置可取任意值。

2. **定义控制信号**：在 `Control.scala` 中用伴生对象 `object Control` 定义各端口的输出值，再定义 `map`。其中每个条目都是“指令模式 `->` 一组控制值”的格式。`default` 是没有匹配项时的默认值。

3. **连接模块端口**：结构体 `ControlSignals` 就是输出端口，包含一个 32 位输入 `inst` 和上表所列的 13 个输出，然后通过 `ListLookup` 译码后逐个将结果连到各个端口之上。

示例：`ADDI` 如何变成控制信号

```scala
// Instructions.scala：固定 funct3=000 和 opcode=0010011
def ADDI = BitPat("b?????????????????000?????0010011")

// Control.map 中的 ADDI 条目，13 项按固定顺序排列
ADDI -> List(PC_4, A_RS1, B_IMM, IMM_I, ALU_ADD, BR_XXX,
             N, ST_XXX, LD_XXX, WB_ALU, Y, CSR.N, N)

// class Control：按位置把选中的控制字接到端口
val ctrlSignals = ListLookup(io.inst, Control.default, Control.map)
io.A_sel := ctrlSignals(1)
io.alu_op := ctrlSignals(4)
io.wb_en := ctrlSignals(10).asBool
```

### 3.5 分支条件判断器

执行条件分支指令（如 `BEQ`、`BLT`）时，处理器在执行级需要判断：**是否跳转**（分支条件）和**跳去哪里**（目标地址）。本模块负责判断是否跳转，纯组合逻辑实现。

**模块端口**

- 目标地址来自 `ALU` 或写回级的旁路转发。
- 通过来自 `Control` 模块传入 `br_type` 信号判断指令类型。
- 跳转判断结果输出 1 位 `taken`，。当 `brCond.io.taken` 为真时，`next_pc` 切向 `alu.io.sum`，并将取指级已取回的顺序指令替换为 `NOP`。

| `br_type` 常量 | 编码值 | 对应指令 | 成立条件（`taken`） |
| --- | --- | --- | --- |
| `BR_XXX` | `0` | 非分支指令 | 恒为 `false` |
| `BR_LTU` | `1` | `BLTU` | 无符号 `rs1 < rs2` |
| `BR_LT` | `2` | `BLT` | 有符号 `rs1 < rs2` |
| `BR_EQ` | `3` | `BEQ` | `rs1 == rs2` |
| `BR_GEU` | `4` | `BGEU` | 无符号 `rs1 >= rs2` |
| `BR_GE` | `5` | `BGE` | 有符号 `rs1 >= rs2` |
| `BR_NE` | `6` | `BNE` | `rs1 != rs2` |

**两种实现：`BrCondSimple` 与 `BrCondArea`**

与 `ALU` 类似，`CoreConfig` 默认使用 `BrCondSimple`，而 `MiniConfig` 将 `makeBrCond` 显式配置为 `new BrCondArea(_)`。

- **`BrCondSimple`**：直接用 `===` 判等、`.asSInt <` 做有符号小于比较、`<` 做无符号小于比较，其余条件直接取反，代码直观。
- **`BrCondArea`**：只实例化一个 `xlen` 位减法器 `diff = io.rs1 - io.rs2`，再推导出全部六种判断，更节省面积。

## 第四章 缓存系统

### 4.1 相关参数

`Tile` 中的 I-Cache 和 D-Cache 共享 `Cache` 构造器，外部访存请求由 `MemArbiter` 汇合到同一总线。区别在于 Core 对 I-Cache 只发读请求，而对 D-Cache 可发读写请求。

`Cache` 的构造函数是 `new Cache(p: CacheConfig, nasti: NastiBundleParameters, xlen: Int)`。

| 构造参数 | 作用 | 解释 |
| --------- | ---- | ---- |
| `p.nWays` | Way 的个数 | 本项目中设置为 1，因此不是组相联 |
| `p.nSets` | Set 的个数 | 其对数就是 Set 索引地址宽度 |
| `p.blockBytes` | CacheLine 的总字节宽度 | 本处设置为 16。业界通常设置为 64 |
| `nasti.addrBits` | 总线读写地址位宽 | |
| `nasti.dataBits` | 总线数据传输位宽 | 本处设置为 64，即每次传输半个 CacheLine。业界常单次传输整个 64 字节 CacheLine，通常设置为 512 |
| `nasti.idBits` | 事务 ID 字段位宽 | 本处无需使用的需求，恒定配置为 0 |
| `xlen` | 处理器字长 | 本项目为 32 位处理器 |

在本项目中，按照相关配置，地址各位的功能如下

| 地址字段 | 位范围 | 作用 |
| --- | --- | --- |
| Tag | `[31:12]`（20 位） | 标识映射到该组的内存行 |
| 组索引 | `[11:4]`（8 位） | 选中 256 Set 之一 |
| 字偏移 | `[3:2]`（2 位） | 选中 CacheLine 中的 4 个字之一 |
| 字节偏移 | `[1:0]`（2 位） | 字内字节位置，用于写掩码 |

`Cache` 的顶层接口是 `CacheModuleIO`，分为面向 Core 的 `io.cpu` 和面向 `MemArbiter` 的 `io.nasti` 两个 Bundle。

| `io.cpu` 端口 | 方向 | 作用 |
| ------------- | ---- | ---- |
| `io.cpu.req.valid` | Core → Cache | `Valid[CacheReq]` 端口协议的 `valid` |
| `io.cpu.req.addr` | Core → Cache | `CacheReq` 地址总线位宽 |
| `io.cpu.req.data` | Core → Cache | `CacheReq` 数据总线位宽 |
| `io.cpu.req.mask` | Core → Cache | `CacheReq` 写数据字节掩码，全零则为读请求 |
| `io.cpu.resp.valid` | Cache → Core | `Valid[CacheResp]` 端口协议的 `valid` |
| `io.cpu.resp.data` | Cache → Core | `CacheResp` 仅读数据需要发回 Core |
| `io.cpu.abort` | Core → Cache | 拉高取消正在进行的写操作 |

| `io.nasti` 端口 | 方向 |
| --------------- | ---- |
| `io.nasti.ar` | Cache → 仲裁器 |
| `io.nasti.r` | 仲裁器 → Cache |
| `io.nasti.aw` | Cache → 仲裁器 |
| `io.nasti.w` | Cache → 仲裁器 |
| `io.nasti.b` | 仲裁器 → Cache |

NASTI 总线的五个通道都为 `Decoupled` 端口协议，使用 `valid/ready` 握手。

### 4.2 基本结构

Cache 的数据主体主要由以下存储元件组成。

| 关键元件 | 类型 | 功能名称 |
| --- | --- | --- |
| `metaMem` | `SyncReadMem` | Tag 存储器（同步读） |
| `dataMem` | `SyncReadMem` | 数据存储器（同步读） |
| `v` | `Reg` | 有效标志位寄存器（异步读） |
| `d` | `Reg` | 脏标志位寄存器（异步读） |

Cache 的控制组件主要由以下存储元件组成。

| 关键元件 | 类型 | 功能名称 |
| -------- | ---- | -------- |
| `state`  | `Reg` | 状态机 |
| `addr_reg`  | `Reg` | 地址暂存 |
| `cpu_data`  | `Reg` | 数据暂存 |
| `cpu_mask`  | `Reg` | 掩码暂存 |

当有请求传递进来时，还需将本次请求的相关信息存储到 `addr_reg`、`cpu_data`、`cpu_mask`  中，供后续组件使用。

### 4.3 状态机切换逻辑

`state` 寄存器用于管理状态机，复位处于 `sIdle`，各状态的去向如下：

1. **`sIdle`（等待请求）**：收到 Core 一侧的有效请求时，直接将地址传递到 Cache 中读取 Tag 和数据。
	- 无有效请求 → 保持 `sIdle`
	- 读请求（掩码为 0）→ `sReadCache`
	- 写请求（掩码非 0）→ `sWriteCache`

2. **`sReadCache`（处理读）**：比较 Tag，命中时返回数据；缺失时发起外部访存。
	- 命中，且无下一笔有效请求 → `sIdle`
	- 命中，且下一笔为读请求 → `sReadCache`
	- 命中，且下一笔为写请求 → `sWriteCache`
	- 缺失、旧行脏且 `aw.fire` → `sWriteBack`
	- 缺失、旧行不脏且 `ar.fire` → `sRefill`
	- 缺失但地址尚未握手 → 保持 `sReadCache`

3. **`sWriteCache`（处理写）**：命中或回填后按掩码写入；`abort` 取消写操作。
	- 命中且 `is_alloc_reg` 为真，或 `abort` 为真 → `sIdle`
	- 命中且不取消，地址尚未握手 → 保持 `sWriteCache`
	- 命中且不取消，旧行脏且 `aw.fire` → `sWriteBack`
	- 命中且不取消，旧行不脏且 `ar.fire` → `sRefill`

4. **`sWriteBack`（写回数据）**：通过 `io.nasti.w` 逐拍发送旧行。
	- 尚未收到最后一拍 → 保持 `sWriteBack`
	- 收到最后一拍（`write_wrap_out`）→ `sWriteAck`

5. **`sWriteAck`（等待写应答）**：拉高 `io.nasti.b.ready`
	- 未收到应答 → 保持 `sWriteAck`
	- 收到应答 → `sRefillReady`

6. **`sRefillReady`（请求新行）**：通过 `io.nasti.ar` 发起新行读取
	- 读地址未握手 → 保持 `sRefillReady`
	- `ar.fire` → `sRefill`

7. **`sRefill`（接收新行）**：按 `read_count` 接收数据；最后一拍写入新 Tag 和整行数据、置有效并清脏
	- 未收齐数据拍 → 保持 `sRefill`
	- 最后一拍握手且原请求为读 → `sIdle`
	- 最后一拍握手且原请求为写 → `sWriteCache`

### 4.4 写回与回填

读写请求在 Cache 缺失时需要回填。若目标 CacheLine 有效且脏，还必须先写回外部存储器。

1. **选择路径**：Cache 根据 `v(idx_reg)` 和 `d(idx_reg)` 判断旧行是否为有效脏行。若不是，直接请求回填新行；若是，先进入写回流程。

2. **写回旧行**：以旧 Tag 和 Set 索引组成写回地址，通过 AW 通道发送写地址，待两个数据拍 W 发送完毕，并收到写应答后，才能回填 CacheLine。

3. **回填新行**：以原请求的 Tag 和 Set 索引，通过 AR 发出读地址，待全都接收完毕后，写入新 Tag 和数据，将有效位置 1、脏位清 0。

4. **完成原请求**：原请求是读时，从新行选出目标字返回；原请求是写时，回到 `sWriteCache` 按字节掩码完成写入，并把新行置脏。

## 第五章 CSR 相关指令

在常规算术与访存之外，处理器还需要一套机制更新内部状态。`riscv-mini` 将控制状态寄存器（CSR）、同步异常检测和 Host 通信相关接口全部集中在 `CSR` 模块中，与写回级紧密配合。

> [!NOTE] 什么是特权架构
>
> RISC-V 特权架构是操作系统、底层固件与处理器硬件之间的重要接口。非特权架构主要描述加减、访存、跳转等程序执行规则，特权架构则进一步规定谁能修改系统配置和控制中断，避免普通程序破坏系统。
>
> **特权级**可以理解为软件的权限身份。现代 RISC-V 的基本特权级如下：
>
> | 特权级 | 名称 | 典型运行软件 |
> | --- | --- | --- |
> | M-mode | 机器模式，权限最高 | 底层固件，如 OpenSBI |
> | S-mode | 监管者模式 | 操作系统内核，如 Linux |
> | U-mode | 用户模式 | 普通应用程序 |
>
> M 模式是必需的，S、U 模式是否实现取决于处理器用途。简单单片机可能只有 M 模式，运行通用操作系统的处理器通常支持 M/S/U。
>
> **特权架构**主要包含三类机制：
>
> - **控制和状态寄存器（CSR）**：用于保存处理器和记录状态，例如中断异常和原指令地址。访问 CSR 要检查权限，普通程序不能随意修改关键配置。
> - **异常与中断处理**：异常由指令同步引发；中断则由定时器或外部设备等异步引发。二者导致处理器转入处理程序，统称为陷阱（trap）。特权架构则规定了陷阱的处理方式。
> - **内存管理与保护**：包括虚拟内存与页表（如 Sv39）、页面读写执行权限和物理内存保护（PMP）。
>
> 本项目 `riscv-mini` 采用**旧式特权规范**，仅支持 Machine（`PRV_M = 3`）与 User（`PRV_U = 0`）两种特权级，使用两级权限栈 `PRV/IE` 与 `PRV1/IE1`，并以 `ERET` 作为异常返回指令。其 CSR 异常返回行为与现代特权规范不同，因此不能把上面 Linux 的 S 模式示例直接套用到本项目。

### 5.1 CSR 指令大全

六种 CSR 指令用于访问和修改对应 12 位 CSR 编号的 CSR 寄存器，每条指令都兼顾读写 CSR 寄存器的双重功能。

指令硬件编码格式（32 位）如下

```text
 31         20 19        15 14    12 11     7 6       0
+-------------+------------+--------+--------+---------+
|  csr[11:0]  | rs1 / zimm | funct3 |   rd   | 1110011 |
+-------------+------------+--------+--------+---------+
     12 位         5 位       3 位     5 位      7 位
```

- **`csr = inst[31:20]`**：目标 CSR 的 12 位编号，注意不是内存地址。
- **`rs1/zimm = inst[19:15]`**：写入 CSR 寄存器的值。`funct3[2] == 0` 时访问寄存器文件，`funct3[2] == 1` 时为立即数，零扩展 32 位后作为操作数。
- **`funct3 = inst[14:12]`**：用于区分六种 CSR 指令。
- **`rd = inst[11:7]`**：所有 CSR 指令都需要将旧值读入此寄存器。
- **`opcode = inst[6:0] = 1110011`（`0x73`）**：CSR 指令主操作码。

| 指令 | `funct3` | 对 CSR 的操作 | 直观含义 |
| --- | --- | --- | --- |
| `CSRRW` | `001` | `CSR ← x[rs1]` | 读旧值，用寄存器值整体替换 |
| `CSRRS` | `010` | `CSR ← old \| x[rs1]` | 读旧值，把掩码为 1 的位设为 1 |
| `CSRRC` | `011` | `CSR ← old & ~x[rs1]` | 读旧值，把掩码为 1 的位清为 0 |
| `CSRRWI` | `101` | `CSR ← zero_extend(zimm)` | 读旧值，用立即数整体替换 |
| `CSRRSI` | `110` | `CSR ← old \| zero_extend(zimm)` | 读旧值，按立即数掩码置位 |
| `CSRRCI` | `111` | `CSR ← old & ~zero_extend(zimm)` | 读旧值，按立即数掩码清零 |

常用伪指令

| 伪指令 | 等价指令 | 特殊用途 |
| --- | --- | --- |
| `csrr rd, csr` | `csrrs rd, csr, x0` | 只读不写 CSR |
| `csrw csr, rs1` | `csrrw x0, csr, rs1` | `CSRRW` 不读 CSR |
| `csrs csr, rs1` | `csrrs x0, csr, rs1` | `CSRRS` 不读 CSR |
| `csrc csr, rs1` | `csrrc x0, csr, rs1` | `CSRRC` 不读 CSR |
| `csrwi csr, zimm` | `csrrwi x0, csr, zimm` | `CSRRWI` 不读 CSR |
| `csrsi csr, zimm` | `csrrsi x0, csr, zimm` | `CSRRSI` 不读 CSR |
| `csrci csr, zimm` | `csrrci x0, csr, zimm` | `CSRRCI` 不读 CSR |

特殊情况：

- **`rd = x0`**：不读 CSR
- **`CSRRS/CSRRC` 的 `rs1 = x0`**：不写 CSR
- **`CSRRSI/CSRRCI` 的 `zimm = 0`**：不写 CSR

> [!NOTE] CSR 指令不包含所有系统指令
>
> 例如 `ECALL`、`EBREAK`、本项目的 `ERET` 和 `MRET/SRET` 并非属于 CSR 指令范畴。

### 5.2 读写规则

6 条 CSR 指令在写回级完成读写：先将目标 CSR 的旧值通过 `csr.io.out` 写回 `rd`，再根据 `cmd` 计算新值 `wdata`。`Control` 为这些指令统一设置了 `PC_0 + inst_kill = Y`，从而在取指级主动插入一个气泡，为写回级完成 CSR 读写留出时间。

- **三类写命令**：`CSR.W` 直接写入 `io.in`；`CSR.S` 按位置 1；`CSR.C` 按位清零（`io.out & ~io.in`）。对于立即数形式（`IMM_Z`），执行级将 5 位 `zimm = inst(19, 15)` 零扩展后锁存进 `ew_reg.csr_in`，寄存器形式则锁存旁路后的 `rs1`。
- **写抑制**：当使用置位或清零指令（`cmd(1) == 1`）且 `rs1` 寄存器编号或 `zimm` 为 `0` 时，不修改 CSR，`wen` 为假，只把旧值写回 `rd`。
- **权限与合法性检查**：`privValid` 检查 `csr_addr(9, 8) <= PRV`（CSR 地址的高 `[9:8]` 位编码最低要求特权级），`csrValid` 检查地址是否位于 `csrFile` 中，`csrRO` 检查是否为只读寄存器（`csr_addr(11, 10) == 2'b11` 或 `mtvec`/`mtdeleg`）。只要 `io.cmd(1, 0).orR` 成立或 `!csrValid || !privValid` 或 `wen && csrRO`，就会触发异常。

### 5.3 CSR 寄存器大全

`riscv-mini` 的每个 CSR 地址对应的读写宽度均为 32 位，编号相差 1 代表选择另一个 CSR，注意不是内部索引偏差 1 个字节。但寄存器的实际有效位可能少于 32。本项目的 CSR 归纳为以下 6 类。

#### 5.2.1 定时寄存器

不带 `h` 的保存低 32 位，带 `h` 的保存高 32 位。

**1. `cycle`：时钟周期计数器**

用于记录经过了多少个时钟周期，常用来测量代码执行耗时。本项目中每个时钟周期加 1，流水线因 Cache 等原因停顿时仍继续计数，因此周期数不等于执行的指令数。

| 地址 | 名称 | 访问权限 |
| --- | --- | --- |
| `0xC00` | `cycle` | 仅读，不允许写 |
| `0xC80` | `cycleh` | 仅读，不允许写 |
| `0x900` | `cyclew` | `cycle` 写别名，可以在 M 模式从此处读写 |
| `0x980` | `cyclehw` | `cycleh` 写别名，可以在 M 模式从此处读写 |

高、低部分均复位为 `0`；写别名与只读地址访问的是同一个底层计数器，而不是独立副本。例如，写入 `cyclew` 会改变随后从 `cycle` 读到的计数值。

```asm
csrr t0, cycle      # 开始时的周期数
# 待测代码
csrr t1, cycle      # 结束时的周期数
sub  t2, t1, t0     # 周期差，包含测量指令本身带来的开销
```

仅比较低 32 位时，应保证测量间隔少于 `2^32` 个周期，并将差值按无符号数解释。若时钟频率固定，耗时可用“周期差 ÷ 时钟频率”换算。

**2. `time`：时间计数器**

同样用于记录经过了多少个时钟周期，`time` 与 `cycle` 都是每个时钟周期增加 1。

| 地址 | 名称 | 访问权限 |
| --- | --- | --- |
| `0xC01` | `time` | 仅读，不允许写 |
| `0xC81` | `timeh` | 仅读，不允许写 |
| `0x701` | `mtime` | `time` 写别名，可以在 S、M 模式从此处读写，但是本系统没有 S 模式 |
| `0x741` | `mtimeh` | `timeh` 写别名，可以在 S、M 模式从此处读写，但是本系统没有 S 模式 |
| `0x901` | `timew` | `time` 写别名，可以在 M 模式从此处读写 |
| `0x981` | `timehw` | `timeh` 写别名，可以在 M 模式从此处读写 |

**3. `instret`：指令计数器**

用于统计退休的指令数，常与 `cycle` 配合分析程序效率。停顿时不递增，不计入 `NOP` 指令，但计入 `ECALL` 与 `EBREAK`。

| 地址 | 名称 | 功能及访问方式 |
| --- | --- | --- |
| `0xC02` | `instret` | 仅读，不允许写 |
| `0xC82` | `instreth` | 仅读，不允许写 |
| `0x902` | `instretw` | `instret` 写别名，可以在 M 模式从此处读写 |
| `0x982` | `instrethw` | `instreth` 写别名，可以在 M 模式从此处读写 |

**4. `mtimecmp`：定时比较寄存器**

用于保存定时比较值。从功能上说，定时器达到设定值后可以产生定时中断，但本项目没有实现时间计数与比较值触发中断的逻辑。

| 地址 | 名称 | 位宽与复位状态 | 访问方式 |
| --- | --- | --- | --- |
| `0x321` | `mtimecmp` | 32 位，无显式复位值，不能假定初值为 `0` | M 模式可读写 |

注意，本项目的 `mtimecmp` 是单个 32 位寄存器。

> [!TIP] 64 位读取
>
> 若要可靠获取两个 32 位 CSR 的完整计数值，可依次读取“高位、低位、高位”，两次高位不同则重试，以避免读取过程中低位溢出造成高低位不一致。

#### 5.2.2 机器信息

机器信息 CSR 用于让软件了解处理器本身：支持什么指令集与特权模式、采用什么实现，以及当前运行在哪个硬件线程上，不可写入。

**1. `mcpuid`：处理器支持哪些能力**

CSR 地址为 `0xF00`，本项目固定返回 `0x00100100`。

`mcpuid` 中的能力标志按字母编号：A 对应 bit 0，B 对应 bit 1，依此类推。因此 I 对应 bit 8，U 对应 bit 20。本项目将这两位置 1，其他能力标志置 0：

```text
I 位：1 << 8  = 0x00000100    支持基础整数指令集
U 位：1 << 20 = 0x00100000    支持 User 模式
两者按位或   = 0x00100100
```

源码还将最高两位 `[31:30]` 设为 `00`，按本项目采用的旧式编码表示 RV32。因此，这个值应结合旧规范解读为“32 位处理器，支持 I 基础整数指令集与 U 模式”。

**2. `mimpid`：采用哪个具体实现**

CSR 地址为 `0xF01`，本项目固定返回 `0x00000000`。

`mimpid` 用来提供处理器实现的标识，可供软件区分不同实现或版本。本项目源码将它标注为未实现，并固定返回 `0`，因此不能从这个值推断具体版本，也不应把它解释为“版本 0”。

**3. `mhartid`：当前是哪个硬件线程**

CSR 地址为 `0xF10`，本项目固定返回 `0x00000000`。

hart（hardware thread）是能够独立执行指令流的硬件执行单元。软件可以读取 `mhartid` 来区分自己运行在哪个 hart 上。本项目只有一个 hart，所以固定返回 `0`。

> [!NOTE] 不要直接套用现代 CSR 定义
>
> 本节沿用仓库旧式特权规范中的名称、地址和编码。现代规范使用 `misa` 描述指令集，并使用 `mimpid`、`mhartid` 的现代地址；不能用现代 CSR 地址表或 `misa` 的位编码直接解释本项目的 `mcpuid`。

#### 5.2.3 权限与陷阱

处理异常时，硬件需要知道当前处于什么权限、应当去哪里执行处理程序，以及是否允许把异常交给较低特权级处理。这三个问题分别对应 `mstatus`、`mtvec` 和 `mtdeleg`，其中仅 `mstatus` 保存可修改的状态，另外两个均只读。

**1. `mstatus`：当前权限与异常前的权限**

CSR 地址为 `0x300`，复位值为 `0x36`，仅 M 模式允许读写。只有低 6 位保存实际状态，其余位恒为 `0`。

```text
位范围      [5:4] [3]  [2:1]  [0]
字段        PRV1  IE1   PRV   IE
复位值       11    0    11     0  = 0x36
```

这 6 位组成两层权限栈：`PRV` 与 `IE` 表示当前特权级和中断使能，`PRV1` 与 `IE1` 保存异常发生前的状态。复位时，特权级均为 M 模式（编码 `3`），中断使能位均为 `0`。

发生异常时，硬件先把当前 `PRV/IE` 保存到 `PRV1/IE1`，再将当前权限切到 M 模式并关闭中断使能；执行 `ERET` 则恢复原权限与中断使能。

**2. `mtvec`：异常处理入口的基地址**

CSR 地址为 `0x301`，固定返回 `0x00000100`，仅 M 模式可读，不可写入，其值为异常入口的基地址。本项目还根据异常发生时的当前特权级 `PRV` 加上偏移：

```text
异常入口 = mtvec + (PRV << 6)
U 模式：0x100 + (0 << 6) = 0x100
M 模式：0x100 + (3 << 6) = 0x1C0
```

这里使用的是进入异常前的 `PRV`，不是 `PRV1`。

**3. `mtdeleg`：是否把异常交给较低特权级**

CSR 地址为 `0x302`，本项目固定返回 `0x00000000`，仅 M 模式可读，不可写入。

委托是指让较低特权级处理某些原本由机器模式接管的陷阱，本项目不支持委托，`mtdeleg` 只保留对应接口。发生异常时，硬件仍切换到 M 模式处理。

#### 5.2.4 中断控制

**1. `mie`：允许哪些中断**

CSR 地址为 `0x304`，复位值为 `0x00000000`，仅 M 模式可读写。仅两位可写，其余位恒为 `0`：

- **bit 7，`MTIE`**：机器定时中断使能，置 `1` 表示允许该类中断。
- **bit 3，`MSIE`**：机器软件中断使能，置 `1` 表示允许该类中断。

**2. `mip`：哪些中断等待处理**

CSR 地址为 `0x344`，复位值为 `0x00000000`，仅 M 模式可读写。仅两位可写，其余位恒为 `0`：

- **bit 7，`MTIP`**：机器定时中断待处理标志。
- **bit 3，`MSIP`**：机器软件中断待处理标志。

#### 5.2.5 陷阱现场与暂存

异常发生后，程序需要知道“哪条指令出错、为什么出错、涉及哪个地址”，还需要一些暂存空间，以下四个寄存器负责实现这一功能，均仅 M 模式可读写，未设置复位值。

**1. `mscratch`：供异常处理程序暂存数据**

CSR 地址为 `0x340`，全 32 位可写。

例如，异常处理程序可以在其中保存上下文区域的地址，或者用 CSR 交换指令暂存一个通用寄存器的值，其中保存什么由软件决定。

**2. `mepc`：异常指令的地址**

CSR 地址为 `0x341`，写入时低两位强制清零。

异常发生时，硬件将异常指令的 PC 保存到 `mepc`，同样清除低两位，使地址按 4 字节对齐。它保存的是异常指令地址，不是自动加 `4` 后的下一条指令地址。

本项目执行 `ERET` 时，从 `mepc` 取得返回目标。处理程序可以修改这个值来决定返回后从哪里继续。例如，若处理完 `ECALL` 后应执行其后一条指令，软件需要将 `mepc` 增加 `4`；否则直接返回会再次执行同一条 `ECALL`。

**3. `mcause`：异常原因**

CSR 地址为 `0x342`，写入时只保留 bit 31 和低 4 位 `[3:0]`，其余位清零。

bit 31 用于区分中断与同步异常，低位保存原因编号。本项目只实现了同步异常，因此 bit 31 为 `0`。例如（仅举例）非法指令对应原因码 `2`，断点对应 `3`，load 地址未对齐对应 `4`。

**4. `mbadaddr`：哪个地址有问题**

CSR 地址为 `0x343`，全 32 位可写。

`mepc` 指出异常指令的位置，`mbadaddr` 记录具体故障地址，由硬件自动更新。例如位于 `0x200` 的 `LW` 访问未对齐地址 `0x1002` 时，`mepc` 保存 `0x200`，`mbadaddr` 保存 `0x1002`，`mcause` 保存 `4`。

#### 5.2.6 Host 通信

用于处理器与外部仿真环境交换数据，可以理解为两个方向相反的数据槽：`mtohost` 供处理器向外发送，`mfromhost` 供处理器读取外部送来的值。不是 RISC-V 的通用标准 CSR 接口。

**1. `mtohost`：处理器向外部发送数据**

CSR 地址为 `0x780`，复位值为 `0x00000000`，仅 M 模式可读写，全 32 位可写。

软件写入 `mtohost` 后，顶层 `tohost` 端口持续输出这个寄存器的值。

**2. `mfromhost`：处理器接收外部数据**

CSR 地址为 `0x781`，仅 M 模式可读写，全 32 位可写，未设置复位值。

外部将 `fromhost.valid` 拉高时，在时钟沿保存 `fromhost.bits`，软件随后可通过 CSR 指令读取。软件也可以直接写入 `mfromhost`，若同一拍既有外部输入又有 CSR 写入，则以 CSR 写入值为准。

## 第六章 中断与异常

### 6.1 同步异常处理

同步异常在执行级收集信号，锁存到写回级后，由 `CSR` 模块以组合逻辑判定 `io.expt`。

当多个异常条件同时满足时，`CSR` 按固定优先级选择唯一原因写入 `mcause`：

- **优先级 1：指令地址未对齐**
  - 判定条件：`iaddrInvalid = pc_check && addr(1)`。
  - 检测与锁存路径：仅在 `pc_sel === PC_ALU` 时锁存 `pc_check`。
  - `mcause` 编码：`0x0`（`InstAddrMisaligned`）。
  - `mbadaddr` 更新：写入 `io.addr`，即目标地址。

- **优先级 2：载入地址未对齐**
  - 判定条件：`laddrInvalid`，即 `LW` 地址末两位非 0，或 `LH/LHU` 地址末位非 0。
  - 检测与锁存路径：执行级译出 `ld_type`，写回级检查 `ew_reg.alu`。
  - `mcause` 编码：`0x4`（`LoadAddrMisaligned`）。
  - `mbadaddr` 更新：写入 `io.addr`，即访存地址。

- **优先级 3：存储地址未对齐**
  - 判定条件：`saddrInvalid`，即 `SW` 地址末两位非 0，或 `SH` 地址末位非 0。
  - 检测与锁存路径：执行级译出 `st_type`，写回级检查 `ew_reg.alu`。
  - `mcause` 编码：`0x6`（`StoreAddrMisaligned`）。
  - `mbadaddr` 更新：写入 `io.addr`，即访存地址。

- **优先级 4：`ECALL` 环境调用**
  - 判定条件：`isEcall`，即 `cmd == P && !csr_addr(0) && !csr_addr(8)`。
  - 检测与锁存路径：执行级译码 `CSR.P`，写回级判定。
  - `mcause` 编码：`0x8 + PRV`，U 模式为 `8`，M 模式为 `11`。
  - `mbadaddr` 更新：不更新。

- **优先级 5：`EBREAK` 断点**
  - 判定条件：`isEbreak`，即 `cmd == P && csr_addr(0) && !csr_addr(8)`。
  - 检测与锁存路径：执行级译码 `CSR.P`，写回级判定。
  - `mcause` 编码：`0x3`（`Breakpoint`）。
  - `mbadaddr` 更新：不更新。

- **优先级 6（最低）：非法指令或非法 CSR 访问**
  - 判定条件：`io.illegal`、非法 CSR、权限不足或写只读 CSR。
  - 检测与锁存路径：译码或写回级 CSR 检查。
  - `mcause` 编码：`0x2`（`IllegalInst`）。
  - `mbadaddr` 更新：不更新。

> [!TIP] `pc_check` 为什么只检查 `PC_ALU`？
>
> 在 `Datapath` 中，`pc_check := (io.ctrl.pc_sel === PC_ALU)`，这意味着只有 `JAL` 和 `JALR` 的计算结果会受 `iaddrInvalid` 检查。条件分支（`BEQ` 等）和顺序取指地址不必检查。

一旦 `io.expt` 为真，写回级立即关闭寄存器写使能（`regFile.io.wen = false`）、拉高 `io.dcache.abort` 取消异常 Store，并在取指级将刚取回的指令替换为 `NOP`，同时把 `next_pc` 指向异常入口 `csr.io.evec`。

进入异常入口 `io.evec = mtvec + (PRV << 6)` 后，`mepc` 保存 `io.pc >> 2 << 2`（低两位强制清零），权限栈压入：`PRV1 := PRV`、`IE1 := IE`、`PRV := PRV_M`、`IE := false`。

`ERET` 返回：`ERET` 在执行级将 `pc_sel` 设为 `PC_EPC`（令 `next_pc` 立即取 `csr.io.epc`，即 `mepc`）并拉高 `inst_kill` 冲刷取指级；下一拍 `ERET` 进入写回级（且 `!stall`），`CSR` 弹出权限栈：`PRV := PRV1`、`IE := IE1`、`PRV1 := PRV_U`、`IE1 := true`。

### 6.2 中断与系统指令的实际边界

尽管 `CSR` 与 `Control` 保留了部分特权架构寄存器与系统指令名称，但在当前实现中存在明确的硬件功能边界：

- **外部与定时中断未接入**：`CSR` 中虽然定义了 `mip`（`MTIP`/`MSIP`）、`mie`（`MTIE`/`MSIE`）与 `mtimecmp`，但 `io.expt` 的表达式完全不包含 `(mip & mie).orR && IE` 或 `time >= mtimecmp` 的判定项。软件可以读写这些寄存器，但**不会触发任何硬件中断陷入**。
- **`WFI` 无停核等待**：`WFI` 在 `Control.map` 中被译码为无写回、顺序推进（`PC_4`、`wb_en = N`、`csr_cmd = CSR.N`）的普通控制字，效果等同于 `NOP`，不会暂停取指或等待中断。
- **`FENCE` 与 `FENCEI` 不维护 Cache 一致性**：`FENCE` 无任何硬件动作；`FENCEI` 仅通过 `PC_0 + inst_kill = Y` 保持 PC 并插入一个气泡，**不会向 I-Cache 或 D-Cache 发送失效或清脏请求**，因此不能据此声称硬件支持自修改代码一致性。
- **NASTI 总线错误未接入**：`Cache` 与 `MemArbiter` 未将 `io.nasti.r.bits.resp` 或 `io.nasti.b.bits.resp` 传回 `Core`，外部存储返回总线错误时不会触发访存异常。

### 6.3 Host 接口

`HostIO(xlen)` 是处理器与外部测试/宿主环境通信的轻量级端口，经 `Datapath -> Core -> Tile` 直接透传到顶层，由 `fromhost`（`Valid(UInt(xlen.W))` 输入）和 `tohost`（`UInt(xlen.W)` 输出）组成。

- **无握手直连语义**：`io.host.tohost` 持续输出寄存器 `mtohost` 的值；当 `io.host.fromhost.valid` 为高时，下一拍将 `io.host.fromhost.bits` 锁存进 `mfromhost`。整个接口**没有 `ready` 反压或应答握手信号**。
- **停顿行为与同周期写入优先级**：`when(io.host.fromhost.valid)` 位于 `when(!io.stall)` 之外，因此流水线停顿时外部依然可以更新 `mfromhost`。若同一拍外部拉高 `fromhost.valid` 且写回级 CSR 指令恰好写入 `mfromhost`（`!stall && !expt && wen && csr_addr === CSR.mfromhost`），按照 Chisel“后赋值覆盖先赋值”的语义，**写回级 CSR 指令的写入会覆盖外部 `fromhost` 的输入**。
- **硬件语义与运行环境约定**：在硬件层面上，`mtohost` 只是普通的 32 位可写 CSR，写入非零值不会让处理器自动停机；诸如“向 `mtohost` 写入 `1` 表示测试通过并退出仿真”属于外部仿真/测试框架（HTIF）对该输出端口的软件约定。

## 第七章 总线仲裁

在 `Tile` 内部，I-Cache（只读）与 D-Cache（读写）各自拥有一套独立的 `NastiBundle` 接口，但芯片外部只有一条共享的 NASTI（AXI4 兼容）主接口。如果两路 Cache 在缺失时同时向外发起突发读写，总线的地址与数据通道就会发生冲突。`MemArbiter`（位于 `Tile.scala`）的作用就是将两路 Cache 的请求串行化，保证外部总线上**同一时刻至多只有一个正在执行的事务**。

### 7.1 五状态机与通道门控

`MemArbiter` 围绕 `MemArbiterState` 定义的五个状态运转：空闲态 `sIdle`，以及四个独占态 `sICacheRead`、`sDCacheRead`、`sDCacheWrite`、`sDCacheAck`。

```mermaid
stateDiagram-v2
    [*] --> sIdle
    sIdle --> sDCacheWrite : "dcache.aw.fire"
    sIdle --> sDCacheRead : "dcache.ar.fire"
    sIdle --> sICacheRead : "icache.ar.fire"
    sDCacheWrite --> sDCacheAck : "dcache.w.fire && w.bits.last"
    sDCacheAck --> sIdle : "nasti.b.fire"
    sDCacheRead --> sIdle : "nasti.r.fire && r.bits.last"
    sICacheRead --> sIdle : "nasti.r.fire && r.bits.last"
```

**空闲态固定优先级**

在 `sIdle` 下，如果多个请求同时到达，`MemArbiter` 采用**固定优先级**仲裁（没有轮询或防饥饿机制）：

$$\text{D-Cache 写地址（AW）} > \text{D-Cache 读地址（AR）} > \text{I-Cache 读地址（AR）}$$

具体到组合逻辑门控（`Tile.scala` 第 25–62 行）：

| 通道 | `sIdle` 时的门控条件 | 独占态时的通道路由 |
| --- | --- | --- |
| **AW**（写地址） | 仅接通 `dcache.aw`（`icache.aw` 置 `DontCare`） | 其余状态 `nasti.aw.valid = false`、`dcache.aw.ready = false` |
| **AR**（读地址） | 仅当 `!nasti.aw.valid` 时允许发读；`dcache.ar.valid` 优先于 `icache.ar` | 其余状态 `nasti.ar.valid = false`，两路 `ar.ready = false` |
| **W**（写数据） | 断开（`nasti.w.valid = false`） | 仅 `sDCacheWrite` 时接通 `dcache.w <-> nasti.w` |
| **B**（写应答） | 断开（`nasti.b.ready = false`） | 仅 `sDCacheAck` 时接通 `nasti.b <-> dcache.b` |
| **R**（读数据） | 断开（`nasti.r.ready = false`） | `sICacheRead` 路由给 `icache.r`；`sDCacheRead` 路由给 `dcache.r` |

> [!IMPORTANT]
> **事务级串行与按状态路由**
> `MemArbiter` **不支持**通过多个事务 ID 并行发起多个未完成（outstanding）请求，也不支持乱序返回。外部返回的写应答 `B` 与读数据 `R` 完全依据当前状态寄存器（`state`）路由到对应 Cache，**事务 ID 不是路由判定依据**。

### 7.2 NASTI 突发参数与握手机制

在默认 `MiniConfig` 下，Cache 行大小为 `blockBytes = 16` 字节（128 位），而 NASTI 数据总线宽度为 `nasti.dataBits = 64` 位（8 字节/拍），因此每次整行传输固定为 `dataBeats = 128 / 64 = 2` 拍。

**默认突发参数（`Cache.scala` 与 `nasti.scala`）**

- **地址通道（`AR` / `AW`）**：`id = 0`（位宽 5 位）、`size = 3`（每拍 $2^3 = 8$ 字节）、`len = dataBeats - 1 = 1`（共 2 拍）、`burst = BurstIncr`（地址递增），地址按 Cache 行对齐（低 `blen = 4` 位清零）。
- **写数据通道（`W`）**：`strb` 传入 `None`，由 `NastiWriteDataBundle` 默认置为全 1（`0xFF`，8 字节全部有效）；第 1 拍 `last = false`，第 2 拍（`write_wrap_out` 为真）置 `last = true`。

**握手与背压保持**

所有 NASTI 通道都遵循标准的 `valid && ready`（`.fire`）握手语义：

- **写回与应答**：D-Cache 在 `sWriteBack` 持续拉高 `w.valid` 并输出当前拍数据，若外部 `nasti.w.ready` 为低（背压），`write_count` 与状态均保持不变，直到连续两次握手完成才进入 `sWriteAck` 并持续拉高 `b.ready` 等待写应答。
- **读地址与回填**：Cache 在 `sRefillReady` 持续拉高 `ar.valid`；进入 `sRefill` 后持续拉高 `r.ready`，仅当 `r.fire` 成立时才把 `r.bits.data` 写入 `refill_buf(read_count)` 并递增 `read_count`。

### 7.3 典型过程：脏行替换与双路竞争

以 D-Cache 发生脏行缺失为例，完整外部总线事务按两段串行执行：

1. **写回旧行（`AW -> W × 2 -> B`）**：D-Cache 在 `sReadCache`/`sWriteCache` 检测到脏行缺失，拉高 `dcache.aw.valid`；`MemArbiter` 在 `sIdle` 握手后切入 `sDCacheWrite`。随后通过 `W` 通道分 2 拍发送旧行 128 位数据（第 2 拍置 `last = 1`），`MemArbiter` 转入 `sDCacheAck` 等待 `nasti.b.fire` 后回到 `sIdle`。
2. **回填新行（`AR -> R × 2`）**：D-Cache 收到写应答后进入 `sRefillReady` 并拉高 `dcache.ar.valid`。若此时 I-Cache 也因缺失拉高了 `icache.ar.valid`，由于仲裁器处于 `sIdle` 且 `dcache.ar` 优先级高于 `icache.ar`，**D-Cache 仍会先获得总线**，进入 `sDCacheRead` 完成 2 拍 `R` 通道回填后才轮到 I-Cache。

反之，若 I-Cache 先在 `sIdle` 拿到总线进入 `sICacheRead`，则即使 D-Cache 随后发生脏行写回，也必须等待 I-Cache 的第 2 拍 `r.bits.last` 到来、仲裁器退回 `sIdle` 后才能发起 `AW`。

### 7.4 协议假设与边界

使用或对接外部总线模型时，需特别注意 `Cache` 与 `MemArbiter` 在实现上的两处简化假设：

- **读结束条件不对称**：`Cache` 侧依靠本地握手拍计数器 `read_wrap_out`（固定计满 `dataBeats = 2` 拍）结束 `sRefill`，**并不检查 `r.bits.last`**；而 `MemArbiter` 依靠 **`nasti.r.fire && nasti.r.bits.last`** 退出 `sICacheRead`/`sDCacheRead`。如果外部从设备发出的突发拍数或 `r.last` 位置与 `dataBeats` 不一致，就会导致一侧已结束而另一侧卡死的状态失配。
- **未处理总线错误响应**：`r.bits.resp` 与 `b.bits.resp` 既没有被 `Cache` 检查，也没有传递到 `Core` 触发访存异常，外部返回错误响应时系统会静默继续运行。
