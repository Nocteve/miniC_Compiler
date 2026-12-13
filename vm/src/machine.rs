//! 虚拟机执行引擎：取指、译码、执行与运行时错误。
//!
//! 依据《寄存器目标指令集与虚拟机规格说明书》第 2、4、5、7、8 章：
//! - 寄存器与变量保存 32 位有符号整数；寄存器带“已初始化”标记，
//!   读取未初始化寄存器报告目标代码错误；
//! - 算术指令 `add`/`sub`/`times`/`div`/`neg` 发生 int32 溢出时报告运行时错误，
//!   `INT32_MIN / -1` 与 `neg INT32_MIN` 按溢出处理；
//! - `div` 除数为 0 报告运行时错误；除法商向零截断；
//! - 标号不占用执行步数，每条实际指令计一个执行步；
//! - 超过最大执行步数时状态记为 `execution-limit`。
//!
//! 扩展的输入输出与线性内存能力：
//! - `readb` 从程序输入读取一个字节（0..=255，EOF 为 -1），`writeb` 原样写出一个字节；
//!   程序的输入输出抽象为 [`ByteInput`]/[`ByteOutput`] 接口，真实运行使用带缓冲的
//!   stdin/stdout，测试与嵌入式场景可替换为内存缓冲区；
//! - `printi`/`printb` 与 `writeb` 走同一输出通道并按序写出；
//! - `mload`/`mstore` 访问独立的线性内存（[`Memory`]，按 32 位字地址读写 int32），
//!   地址为负或越界时报告运行时错误。

use crate::assembly::{Assembly, Entry, Instr};
use std::collections::HashMap;
use std::io::{BufReader, BufWriter, Read, Write};

/// 默认线性内存大小：16_777_216 个 32 位字单元（共 64 MiB）。
pub const DEFAULT_MEMORY_WORDS: usize = 16_777_216;

/// 执行结束状态。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Status {
    /// 正常执行到 `halt`。
    Ok,
    /// MiniC 运行时错误（除零、整数溢出）。
    RuntimeError,
    /// 目标代码错误（如读取未初始化寄存器）。
    TargetError,
    /// 超过执行步数限制。
    ExecutionLimit,
}

impl Status {
    pub fn as_str(&self) -> &'static str {
        match self {
            Status::Ok => "ok",
            Status::RuntimeError => "runtime-error",
            Status::TargetError => "target-error",
            Status::ExecutionLimit => "execution-limit",
        }
    }

    /// 进程退出状态（架构文档 6.4）。
    pub fn exit_code(&self) -> u8 {
        match self {
            Status::Ok => 0,
            Status::RuntimeError => 1,
            Status::TargetError => 2,
            Status::ExecutionLimit => 3,
        }
    }
}

/// 错误类别：MiniC 运行时错误与目标代码错误分开标识。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ErrorCategory {
    Runtime,
    Target,
}

impl ErrorCategory {
    pub fn as_str(&self) -> &'static str {
        match self {
            ErrorCategory::Runtime => "runtime",
            ErrorCategory::Target => "target",
        }
    }
}

/// 执行期错误（运行时错误或动态发现的目标代码错误）。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ExecError {
    pub category: ErrorCategory,
    /// 机器可读的错误类别，如 `divide-by-zero`、`overflow`、`uninitialized-register`。
    pub kind: &'static str,
    pub message: String,
    /// 出错指令的条目下标（asm_index）。
    pub asm_index: usize,
    /// 出错指令在目标文件中的行号。
    pub asm_line: usize,
    /// 错误发生前的执行步数。
    pub steps: u64,
}

/// 单条执行轨迹记录。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TraceEvent {
    /// 执行步数（1 起始）。
    pub step: u64,
    /// 目标指令条目下标（asm_index）。
    pub asm_index: usize,
    pub opcode: &'static str,
    /// 被修改的寄存器（如 `r3`）。
    pub written_register: Option<u32>,
    /// 被修改的变量（如 `v1`）。
    pub written_variable: Option<String>,
    /// 被修改的线性内存字地址（如 `7`）。
    pub written_memory: Option<usize>,
    /// 修改后的值。
    pub value: Option<i32>,
}

/// 程序输入接口：`readb` 从该通道逐字节读取。
pub trait ByteInput {
    /// 读取一个字节：`Ok(0..=255)` 为数据字节，`Ok(-1)` 表示 EOF，`Err` 为读取失败。
    fn read_byte(&mut self) -> Result<i32, String>;
}

/// 程序输出接口：`writeb`/`printi`/`printb` 共用同一通道，保证按序写出。
pub trait ByteOutput {
    fn write_byte(&mut self, byte: u8) -> Result<(), String>;
    /// 冲刷内部缓冲；无缓冲的实现可保留默认空操作。
    fn flush(&mut self) -> Result<(), String> {
        Ok(())
    }
}

/// 基于真实 stdin 的带缓冲程序输入。
pub struct StdinByteInput {
    inner: BufReader<std::io::Stdin>,
}

impl StdinByteInput {
    pub fn new() -> StdinByteInput {
        StdinByteInput {
            inner: BufReader::new(std::io::stdin()),
        }
    }
}

impl Default for StdinByteInput {
    fn default() -> Self {
        Self::new()
    }
}

impl ByteInput for StdinByteInput {
    fn read_byte(&mut self) -> Result<i32, String> {
        let mut byte = [0u8; 1];
        match self.inner.read(&mut byte) {
            Ok(0) => Ok(-1),
            Ok(_) => Ok(byte[0] as i32),
            Err(error) => Err(error.to_string()),
        }
    }
}

/// 基于真实 stdout 的带缓冲程序输出。
pub struct StdoutByteOutput {
    inner: BufWriter<std::io::Stdout>,
}

impl StdoutByteOutput {
    pub fn new() -> StdoutByteOutput {
        StdoutByteOutput {
            inner: BufWriter::new(std::io::stdout()),
        }
    }
}

impl Default for StdoutByteOutput {
    fn default() -> Self {
        Self::new()
    }
}

impl ByteOutput for StdoutByteOutput {
    fn write_byte(&mut self, byte: u8) -> Result<(), String> {
        self.inner
            .write_all(&[byte])
            .map_err(|error| error.to_string())
    }

    fn flush(&mut self) -> Result<(), String> {
        Write::flush(&mut self.inner).map_err(|error| error.to_string())
    }
}

impl<T: AsRef<[u8]>> ByteInput for std::io::Cursor<T> {
    fn read_byte(&mut self) -> Result<i32, String> {
        let mut byte = [0u8; 1];
        match self.read(&mut byte) {
            Ok(0) => Ok(-1),
            Ok(_) => Ok(byte[0] as i32),
            Err(error) => Err(error.to_string()),
        }
    }
}

impl<R: Read> ByteInput for BufReader<R> {
    fn read_byte(&mut self) -> Result<i32, String> {
        let mut byte = [0u8; 1];
        match self.read(&mut byte) {
            Ok(0) => Ok(-1),
            Ok(_) => Ok(byte[0] as i32),
            Err(error) => Err(error.to_string()),
        }
    }
}

impl ByteOutput for Vec<u8> {
    fn write_byte(&mut self, byte: u8) -> Result<(), String> {
        self.push(byte);
        Ok(())
    }
}

impl<T: ByteOutput + ?Sized> ByteOutput for &mut T {
    fn write_byte(&mut self, byte: u8) -> Result<(), String> {
        (**self).write_byte(byte)
    }

    fn flush(&mut self) -> Result<(), String> {
        (**self).flush()
    }
}

impl<W: Write> ByteOutput for BufWriter<W> {
    fn write_byte(&mut self, byte: u8) -> Result<(), String> {
        self.write_all(&[byte]).map_err(|error| error.to_string())
    }

    fn flush(&mut self) -> Result<(), String> {
        Write::flush(self).map_err(|error| error.to_string())
    }
}

/// 线性内存：独立的一维 int32 存储空间，按 32 位字地址随机访问。
pub struct Memory {
    cells: Vec<i32>,
}

impl Memory {
    /// 创建全部初始化为 0 的线性内存；字数为 0 或分配失败时返回错误。
    pub fn try_new(words: usize) -> Result<Memory, String> {
        if words == 0 {
            return Err("memory word count must be positive".to_string());
        }
        let mut cells: Vec<i32> = Vec::new();
        cells
            .try_reserve_exact(words)
            .map_err(|_| format!("cannot allocate {words} memory words"))?;
        cells.resize(words, 0);
        Ok(Memory { cells })
    }

    /// 字单元总数。
    pub fn words(&self) -> usize {
        self.cells.len()
    }
}

/// 执行结果。
#[derive(Debug, Clone)]
pub struct ExecOutcome {
    pub status: Status,
    pub steps: u64,
    /// 所有存储单元的最终值（声明顺序）。
    pub variables: Vec<(String, i32)>,
    pub error: Option<ExecError>,
    pub trace: Vec<TraceEvent>,
    /// 正常执行到 `halt` 时的条目下标与目标文件行号（其他结束方式均为 None），
    /// 供输出冲刷失败的错误定位使用。
    pub halt_location: Option<(usize, usize)>,
}

/// 执行参数。
#[derive(Debug, Clone, Copy)]
pub struct ExecOptions {
    pub max_steps: u64,
    /// 是否记录执行轨迹。
    pub collect_trace: bool,
    /// 线性内存的字单元数（默认 16_777_216，即 64 MiB）。
    pub memory_words: usize,
}

impl Default for ExecOptions {
    fn default() -> Self {
        ExecOptions {
            max_steps: crate::assembly::DEFAULT_MAX_STEPS,
            collect_trace: false,
            memory_words: DEFAULT_MEMORY_WORDS,
        }
    }
}

/// 带“已初始化”标记的寄存器文件。
struct RegisterFile {
    slots: Vec<Option<i32>>,
}

impl RegisterFile {
    fn new() -> RegisterFile {
        RegisterFile { slots: vec![None] }
    }

    fn grow(&mut self, index: usize) {
        if index >= self.slots.len() {
            self.slots.resize(index + 1, None);
        }
    }

    fn read(&mut self, number: u32) -> Result<i32, ()> {
        self.grow(number as usize);
        self.slots[number as usize].ok_or(())
    }

    fn write(&mut self, number: u32, value: i32) {
        self.grow(number as usize);
        self.slots[number as usize] = Some(value);
    }
}

/// 执行目标程序（输入来自真实 stdin，输出写入真实 stdout，带缓冲并在返回前冲刷）。
pub fn execute(assembly: &Assembly, options: ExecOptions) -> ExecOutcome {
    let mut input = StdinByteInput::new();
    let mut output = StdoutByteOutput::new();
    execute_io(assembly, &options, &mut input, &mut output)
}

/// 执行目标程序，输入输出由调用方提供的通道实现（测试可用内存缓冲区）。
///
/// 程序结束或出错返回前都会尽力冲刷输出缓冲；冲刷失败不改变执行状态。
pub fn execute_io(
    assembly: &Assembly,
    options: &ExecOptions,
    input: &mut dyn ByteInput,
    output: &mut dyn ByteOutput,
) -> ExecOutcome {
    let mut memory = match Memory::try_new(options.memory_words) {
        Ok(memory) => memory,
        Err(message) => {
            return ExecOutcome {
                status: Status::TargetError,
                steps: 0,
                variables: assembly
                    .variables
                    .iter()
                    .map(|name| (name.clone(), 0))
                    .collect(),
                error: Some(ExecError {
                    category: ErrorCategory::Target,
                    kind: "memory-allocation-failed",
                    message,
                    asm_index: assembly.entry_point(),
                    asm_line: 0,
                    steps: 0,
                }),
                trace: Vec::new(),
                halt_location: None,
            };
        }
    };
    let mut outcome = run(assembly, options, &mut memory, input, output);
    // 正常结束及出错返回前都尽力冲刷输出缓冲，保证缓冲的字节先于宿主输出。
    if let Err(message) = output.flush() {
        // 宿主输出失败是 MiniC 运行时错误；执行已有错误时保留原错误。
        if outcome.error.is_none() {
            let (asm_index, asm_line) =
                outcome.halt_location.unwrap_or((assembly.entry_point(), 0));
            outcome.status = Status::RuntimeError;
            outcome.error = Some(ExecError {
                category: ErrorCategory::Runtime,
                kind: "io-error",
                message: format!("failed to write to stdout: {message}"),
                asm_index,
                asm_line,
                steps: outcome.steps,
            });
        }
    }
    outcome
}

fn run(
    assembly: &Assembly,
    options: &ExecOptions,
    memory: &mut Memory,
    input: &mut dyn ByteInput,
    output: &mut dyn ByteOutput,
) -> ExecOutcome {
    let mut registers = RegisterFile::new();
    let mut variables: HashMap<String, i32> = assembly
        .variables
        .iter()
        .map(|name| (name.clone(), 0))
        .collect();
    let mut pc = assembly.entry_point();
    let mut steps = 0u64;
    let mut trace = Vec::new();
    if options.collect_trace {
        trace.reserve(1024);
    }

    loop {
        if pc >= assembly.entries.len() {
            return ExecOutcome {
                status: Status::TargetError,
                steps,
                variables: final_variables(assembly, &variables),
                error: Some(ExecError {
                    category: ErrorCategory::Target,
                    kind: "missing-halt",
                    message: "program counter left the instruction area without executing halt"
                        .to_string(),
                    asm_index: pc,
                    asm_line: *assembly.entry_lines.last().unwrap_or(&0),
                    steps,
                }),
                trace,
                halt_location: None,
            };
        }
        // 取指：跳过标号条目（不占用执行步数）。
        let entry = &assembly.entries[pc];
        let instr = match entry {
            Entry::Label(_) => {
                pc += 1;
                continue;
            }
            Entry::Instr(instr) => instr,
        };

        // 步数保护。
        if steps >= options.max_steps {
            return ExecOutcome {
                status: Status::ExecutionLimit,
                steps,
                variables: final_variables(assembly, &variables),
                error: Some(ExecError {
                    category: ErrorCategory::Target,
                    kind: "execution-limit",
                    message: format!("execution step limit ({}) exceeded", options.max_steps),
                    asm_index: pc,
                    asm_line: assembly.entry_lines[pc],
                    steps,
                }),
                trace,
                halt_location: None,
            };
        }
        steps += 1;

        let asm_index = pc;
        let asm_line = assembly.entry_lines[pc];
        let make_error =
            |category: ErrorCategory, kind: &'static str, message: String| -> ExecError {
                ExecError {
                    category,
                    kind,
                    message,
                    asm_index,
                    asm_line,
                    steps,
                }
            };

        let mut advance = true;
        let mut written_register: Option<u32> = None;
        let mut written_variable: Option<String> = None;
        let mut written_memory: Option<usize> = None;
        let mut value: Option<i32> = None;

        macro_rules! read_reg {
            ($number:expr) => {
                match registers.read($number) {
                    Ok(v) => v,
                    Err(()) => {
                        fail!(
                            ErrorCategory::Target,
                            "uninitialized-register",
                            format!("read from uninitialized register r{}", $number)
                        );
                    }
                }
            };
        }

        macro_rules! fail {
            ($category:expr, $kind:expr, $message:expr) => {{
                return ExecOutcome {
                    status: if $category == ErrorCategory::Runtime {
                        Status::RuntimeError
                    } else {
                        Status::TargetError
                    },
                    steps,
                    variables: final_variables(assembly, &variables),
                    error: Some(make_error($category, $kind, $message)),
                    trace,
                    halt_location: None,
                };
            }};
        }

        // 线性内存地址检查：负地址与越界均为运行时错误。
        let check_address = |addr: i32| -> Result<usize, (&'static str, String)> {
            if addr < 0 {
                return Err((
                    "negative-address",
                    format!("negative memory address: {addr}"),
                ));
            }
            let index = addr as usize;
            if index >= memory.words() {
                return Err((
                    "address-out-of-bounds",
                    format!(
                        "memory address {addr} out of bounds ({} words available)",
                        memory.words()
                    ),
                ));
            }
            Ok(index)
        };

        macro_rules! checked_address {
            ($addr:expr) => {
                match check_address($addr) {
                    Ok(index) => index,
                    Err((kind, message)) => fail!(ErrorCategory::Runtime, kind, message),
                }
            };
        }

        macro_rules! write_all {
            ($bytes:expr) => {
                if let Err(message) = write_bytes(output, $bytes) {
                    fail!(
                        ErrorCategory::Runtime,
                        "io-error",
                        format!("failed to write to stdout: {message}")
                    );
                }
            };
        }

        match instr {
            Instr::Movn(imm, dest) => {
                registers.write(*dest, *imm);
                written_register = Some(*dest);
                value = Some(*imm);
            }
            Instr::Mov(src, dest) => {
                let v = read_reg!(*src);
                registers.write(*dest, v);
                written_register = Some(*dest);
                value = Some(v);
            }
            Instr::Load(name, dest) => {
                let v = variables[name];
                registers.write(*dest, v);
                written_register = Some(*dest);
                value = Some(v);
            }
            Instr::Store(src, name) => {
                let v = read_reg!(*src);
                variables.insert(name.clone(), v);
                written_variable = Some(name.clone());
                value = Some(v);
            }
            Instr::Add(a, b, dest) => {
                let (x, y) = (read_reg!(*a), read_reg!(*b));
                match x.checked_add(y) {
                    Some(v) => {
                        registers.write(*dest, v);
                        written_register = Some(*dest);
                        value = Some(v);
                    }
                    None => fail!(
                        ErrorCategory::Runtime,
                        "overflow",
                        format!("addition overflow: {x} + {y}")
                    ),
                }
            }
            Instr::Sub(a, b, dest) => {
                let (x, y) = (read_reg!(*a), read_reg!(*b));
                match x.checked_sub(y) {
                    Some(v) => {
                        registers.write(*dest, v);
                        written_register = Some(*dest);
                        value = Some(v);
                    }
                    None => fail!(
                        ErrorCategory::Runtime,
                        "overflow",
                        format!("subtraction overflow: {x} - {y}")
                    ),
                }
            }
            Instr::Times(a, b, dest) => {
                let (x, y) = (read_reg!(*a), read_reg!(*b));
                match x.checked_mul(y) {
                    Some(v) => {
                        registers.write(*dest, v);
                        written_register = Some(*dest);
                        value = Some(v);
                    }
                    None => fail!(
                        ErrorCategory::Runtime,
                        "overflow",
                        format!("multiplication overflow: {x} * {y}")
                    ),
                }
            }
            Instr::Div(a, b, dest) => {
                let (x, y) = (read_reg!(*a), read_reg!(*b));
                if y == 0 {
                    fail!(
                        ErrorCategory::Runtime,
                        "divide-by-zero",
                        format!("division by zero: {x} / 0")
                    );
                }
                if x == i32::MIN && y == -1 {
                    fail!(
                        ErrorCategory::Runtime,
                        "overflow",
                        format!("division overflow: {x} / {y}")
                    );
                }
                let v = x / y; // 商向零截断
                registers.write(*dest, v);
                written_register = Some(*dest);
                value = Some(v);
            }
            Instr::Neg(src, dest) => {
                let x = read_reg!(*src);
                match x.checked_neg() {
                    Some(v) => {
                        registers.write(*dest, v);
                        written_register = Some(*dest);
                        value = Some(v);
                    }
                    None => fail!(
                        ErrorCategory::Runtime,
                        "overflow",
                        format!("negation overflow: -({x})")
                    ),
                }
            }
            Instr::Not(src, dest) => {
                let x = read_reg!(*src);
                let v = if x == 0 { 1 } else { 0 };
                registers.write(*dest, v);
                written_register = Some(*dest);
                value = Some(v);
            }
            Instr::Lt(a, b, dest)
            | Instr::Gt(a, b, dest)
            | Instr::Le(a, b, dest)
            | Instr::Ge(a, b, dest)
            | Instr::Eq(a, b, dest)
            | Instr::Ne(a, b, dest) => {
                let (x, y) = (read_reg!(*a), read_reg!(*b));
                let v = match instr {
                    Instr::Lt(..) => x < y,
                    Instr::Gt(..) => x > y,
                    Instr::Le(..) => x <= y,
                    Instr::Ge(..) => x >= y,
                    Instr::Eq(..) => x == y,
                    _ => x != y,
                } as i32;
                registers.write(*dest, v);
                written_register = Some(*dest);
                value = Some(v);
            }
            Instr::Jmp(target) => {
                pc = *target;
                advance = false;
            }
            Instr::Cjmp(cond, target_true, target_false) => {
                let condition = read_reg!(*cond);
                pc = if condition != 0 {
                    *target_true
                } else {
                    *target_false
                };
                advance = false; // cjmp 不修改条件寄存器
            }
            Instr::Printi(src) => {
                let v = read_reg!(*src);
                write_all!(format!("{v}\n").as_bytes());
            }
            Instr::Printb(src) => {
                let v = read_reg!(*src);
                let text = if v != 0 { "true\n" } else { "false\n" };
                write_all!(text.as_bytes());
            }
            Instr::Readb(dest) => match input.read_byte() {
                Ok(byte) => {
                    registers.write(*dest, byte);
                    written_register = Some(*dest);
                    value = Some(byte);
                }
                Err(message) => fail!(
                    ErrorCategory::Runtime,
                    "io-error",
                    format!("failed to read from stdin: {message}")
                ),
            },
            Instr::Writeb(src) => {
                let v = read_reg!(*src);
                if !(0..=255).contains(&v) {
                    fail!(
                        ErrorCategory::Runtime,
                        "byte-out-of-range",
                        format!("writeb operand out of byte range: {v} (expected 0..=255)")
                    );
                }
                if let Err(message) = output.write_byte(v as u8) {
                    fail!(
                        ErrorCategory::Runtime,
                        "io-error",
                        format!("failed to write to stdout: {message}")
                    );
                }
            }
            Instr::Mload(addr_reg, dest) => {
                let addr = read_reg!(*addr_reg);
                let index = checked_address!(addr);
                let v = memory.cells[index];
                registers.write(*dest, v);
                written_register = Some(*dest);
                value = Some(v);
            }
            Instr::Mstore(value_reg, addr_reg) => {
                let v = read_reg!(*value_reg);
                let addr = read_reg!(*addr_reg);
                let index = checked_address!(addr);
                memory.cells[index] = v;
                written_memory = Some(index);
                value = Some(v);
            }
            Instr::Halt => {
                if options.collect_trace {
                    trace.push(TraceEvent {
                        step: steps,
                        asm_index,
                        opcode: "halt",
                        written_register: None,
                        written_variable: None,
                        written_memory: None,
                        value: None,
                    });
                }
                return ExecOutcome {
                    status: Status::Ok,
                    steps,
                    variables: final_variables(assembly, &variables),
                    error: None,
                    trace,
                    halt_location: Some((asm_index, asm_line)),
                };
            }
        }

        if options.collect_trace {
            trace.push(TraceEvent {
                step: steps,
                asm_index,
                opcode: instr.mnemonic(),
                written_register,
                written_variable,
                written_memory,
                value,
            });
        }

        if advance {
            pc += 1;
        }
    }
}

fn final_variables(assembly: &Assembly, variables: &HashMap<String, i32>) -> Vec<(String, i32)> {
    assembly
        .variables
        .iter()
        .map(|name| (name.clone(), variables[name]))
        .collect()
}

/// 经程序输出通道逐字节写出一段数据。
fn write_bytes(output: &mut dyn ByteOutput, bytes: &[u8]) -> Result<(), String> {
    for &byte in bytes {
        output.write_byte(byte)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::assembly::parse_assembly;

    fn run(source: &str) -> ExecOutcome {
        let asm = parse_assembly(source).expect("load failed");
        execute(
            &asm,
            ExecOptions {
                memory_words: 1024,
                ..ExecOptions::default()
            },
        )
    }

    const HEADER: &str = ".target cminus-reg-v1\n.int v1\n.int v2\nmain:\n";

    #[test]
    fn executes_arithmetic_and_halt() {
        let outcome = run(&format!(
            "{HEADER}    movn 6, r1\n    movn 2, r2\n    add r1, r2, r3\n    sub r1, r2, r4\n    times r1, r2, r5\n    div r1, r2, r6\n    store r3, [v1]\n    store r6, [v2]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.steps, 9);
        assert_eq!(
            outcome.variables,
            vec![("v1".to_string(), 8), ("v2".to_string(), 3)]
        );
    }

    #[test]
    fn division_truncates_toward_zero() {
        let outcome = run(&format!(
            "{HEADER}    movn -7, r1\n    movn 2, r2\n    div r1, r2, r3\n    store r3, [v1]\n    movn 7, r4\n    movn -2, r5\n    div r4, r5, r6\n    store r6, [v2]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), -3));
        assert_eq!(outcome.variables[1], ("v2".to_string(), -3));
    }

    #[test]
    fn comparisons_produce_zero_or_one() {
        let outcome = run(&format!(
            "{HEADER}    movn 3, r1\n    movn 4, r2\n    lt r1, r2, r3\n    store r3, [v1]\n    ge r1, r2, r4\n    store r4, [v2]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 1));
        assert_eq!(outcome.variables[1], ("v2".to_string(), 0));
    }

    #[test]
    fn overlapping_source_and_destination_registers() {
        // 所有指令先完整读取两个源操作数再写目标寄存器。
        let outcome = run(&format!(
            "{HEADER}    movn 5, r1\n    movn 7, r2\n    add r1, r2, r1\n    store r1, [v1]\n    neg r1, r1\n    store r1, [v2]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 12));
        assert_eq!(outcome.variables[1], ("v2".to_string(), -12));
    }

    #[test]
    fn cjmp_branches_true_and_false() {
        // 真分支：v1 = 1；假分支：v1 = 2。
        let outcome = run(&format!(
            "{HEADER}    movn 1, r1\n    cjmp r1, L1, L2\nL1:\n    movn 10, r2\n    store r2, [v1]\n    jmp L3\nL2:\n    movn 20, r3\n    store r3, [v1]\nL3:\n    movn 0, r4\n    cjmp r4, L4, L5\nL4:\n    movn 30, r5\n    store r5, [v2]\n    jmp L6\nL5:\n    movn 40, r6\n    store r6, [v2]\nL6:\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 10));
        assert_eq!(outcome.variables[1], ("v2".to_string(), 40));
    }

    #[test]
    fn backward_jump_loop() {
        // v1 = 5 递减到 0，v2 累加 v1。
        let outcome = run(&format!(
            "{HEADER}    movn 5, r1\n    store r1, [v1]\n    movn 0, r2\n    store r2, [v2]\nL1:\n    load [v1], r3\n    movn 0, r4\n    eq r3, r4, r5\n    cjmp r5, L2, L3\nL3:\n    load [v2], r6\n    add r6, r3, r7\n    store r7, [v2]\n    movn 1, r8\n    sub r3, r8, r9\n    store r9, [v1]\n    jmp L1\nL2:\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 0));
        assert_eq!(outcome.variables[1], ("v2".to_string(), 15));
    }

    #[test]
    fn divide_by_zero_is_runtime_error() {
        let outcome = run(&format!(
            "{HEADER}    movn 1, r1\n    movn 0, r2\n    div r1, r2, r3\n    store r3, [v1]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::RuntimeError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.category, ErrorCategory::Runtime);
        assert_eq!(error.kind, "divide-by-zero");
        assert_eq!(error.steps, 3);
    }

    #[test]
    fn overflow_add_sub_mul_neg_div() {
        for (name, body) in [
            (
                "add",
                "    movn 2147483647, r1\n    movn 1, r2\n    add r1, r2, r3\n",
            ),
            (
                "sub",
                "    movn -2147483648, r1\n    movn 1, r2\n    sub r1, r2, r3\n",
            ),
            (
                "times",
                "    movn 65536, r1\n    movn 65536, r2\n    times r1, r2, r3\n",
            ),
            ("neg", "    movn -2147483648, r1\n    neg r1, r2\n"),
            (
                "div",
                "    movn -2147483648, r1\n    movn -1, r2\n    div r1, r2, r3\n",
            ),
        ] {
            let outcome = run(&format!("{HEADER}{body}    halt\n"));
            assert_eq!(
                outcome.status,
                Status::RuntimeError,
                "{name} should overflow"
            );
            let error = outcome.error.expect("missing error");
            assert_eq!(error.kind, "overflow", "{name}");
            assert_eq!(error.category, ErrorCategory::Runtime);
        }
    }

    #[test]
    fn runtime_error_stops_program_and_reports_steps() {
        let outcome = run(&format!(
            "{HEADER}    movn 9, r1\n    store r1, [v1]\n    movn 1, r2\n    movn 0, r3\n    div r2, r3, r4\n    store r4, [v1]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::RuntimeError);
        assert_eq!(outcome.error.as_ref().unwrap().steps, 5);
        // 错误前的写入保留，错误指令不产生结果。
        assert_eq!(outcome.variables[0], ("v1".to_string(), 9));
    }

    #[test]
    fn unexecuted_divide_by_zero_is_not_an_error() {
        let outcome = run(&format!(
            "{HEADER}    movn 0, r1\n    cjmp r1, L1, L2\nL1:\n    movn 1, r2\n    movn 0, r3\n    div r2, r3, r4\n    store r4, [v1]\nL2:\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 0));
    }

    #[test]
    fn reading_uninitialized_register_is_target_error() {
        let outcome = run(&format!("{HEADER}    add r9, r1, r2\n    halt\n"));
        assert_eq!(outcome.status, Status::TargetError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.category, ErrorCategory::Target);
        assert_eq!(error.kind, "uninitialized-register");
    }

    #[test]
    fn conditional_register_remains_legal_across_loop_iterations() {
        // 循环中 r1 只在入口初始化一次，后续迭代读取合法。
        let outcome = run(&format!(
            "{HEADER}    movn 1, r1\n    store r1, [v1]\nL1:\n    load [v1], r2\n    movn 3, r3\n    lt r2, r3, r4\n    cjmp r4, L2, L3\nL2:\n    movn 1, r5\n    add r2, r5, r6\n    store r6, [v1]\n    jmp L1\nL3:\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 3));
    }

    #[test]
    fn execution_limit_stops_infinite_loop() {
        let asm = parse_assembly(".target cminus-reg-v1\nmain:\n    jmp main\n    halt\n")
            .expect("load failed");
        let outcome = execute(
            &asm,
            ExecOptions {
                max_steps: 100,
                ..ExecOptions::default()
            },
        );
        assert_eq!(outcome.status, Status::ExecutionLimit);
        assert_eq!(outcome.steps, 100);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.kind, "execution-limit");
    }

    #[test]
    fn labels_do_not_consume_steps() {
        let outcome = run(&format!("{HEADER}L1:\nL2:\n    movn 1, r1\n    halt\n"));
        assert_eq!(outcome.steps, 2);
    }

    #[test]
    fn printb_and_printi_execute() {
        let outcome = run(&format!(
            "{HEADER}    movn 0, r1\n    printb r1\n    movn 5, r2\n    printi r2\n    printb r2\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
    }

    #[test]
    fn not_produces_boolean_values() {
        let outcome = run(&format!(
            "{HEADER}    movn 0, r1\n    not r1, r2\n    store r2, [v1]\n    not r2, r3\n    store r3, [v2]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 1));
        assert_eq!(outcome.variables[1], ("v2".to_string(), 0));
    }

    #[test]
    fn cjmp_does_not_modify_condition_register() {
        let outcome = run(&format!(
            "{HEADER}    movn 7, r1\n    cjmp r1, L1, L2\nL2:\n    halt\nL1:\n    movn 42, r2\n    store r2, [v1]\n    halt\n"
        ));
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 42));
    }

    // ---- 字节输入输出与线性内存 ----

    fn run_io(source: &str, input_bytes: &[u8]) -> (ExecOutcome, Vec<u8>) {
        // 测试默认使用小内存；需要特定容量的用例显式传入。
        run_io_with_memory(source, input_bytes, 1024)
    }

    fn run_io_with_memory(
        source: &str,
        input_bytes: &[u8],
        memory_words: usize,
    ) -> (ExecOutcome, Vec<u8>) {
        let asm = parse_assembly(source).expect("load failed");
        let mut input = std::io::Cursor::new(input_bytes.to_vec());
        let mut output: Vec<u8> = Vec::new();
        let options = ExecOptions {
            memory_words,
            ..ExecOptions::default()
        };
        let outcome = execute_io(&asm, &options, &mut input, &mut output);
        (outcome, output)
    }

    const IO_HEADER: &str = ".target cminus-reg-v1\n.int v1\n.int v2\n.int v3\nmain:\n";

    #[test]
    fn readb_reads_ascii_bytes_and_counts_steps() {
        let (outcome, output) = run_io(
            &format!(
                "{IO_HEADER}    readb r1\n    store r1, [v1]\n    readb r2\n    store r2, [v2]\n    halt\n"
            ),
            b"Hi",
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.steps, 5);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 72));
        assert_eq!(outcome.variables[1], ("v2".to_string(), 105));
        assert!(output.is_empty());
    }

    #[test]
    fn readb_writes_minus_one_on_eof() {
        // 数据耗尽后每次 readb 都得到 -1。
        let (outcome, _) = run_io(
            &format!(
                "{IO_HEADER}    readb r1\n    store r1, [v1]\n    readb r2\n    readb r3\n    store r3, [v2]\n    halt\n"
            ),
            b"A",
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 65));
        assert_eq!(outcome.variables[1], ("v2".to_string(), -1));
    }

    #[test]
    fn readb_on_empty_input_is_eof_immediately() {
        let (outcome, _) = run_io(
            &format!("{IO_HEADER}    readb r1\n    store r1, [v1]\n    halt\n"),
            b"",
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), -1));
        assert_eq!(outcome.steps, 3);
    }

    struct FailingInput;

    impl ByteInput for FailingInput {
        fn read_byte(&mut self) -> Result<i32, String> {
            Err("input failure".to_string())
        }
    }

    #[test]
    fn readb_failure_is_io_error_runtime_error() {
        let asm =
            parse_assembly(&format!("{IO_HEADER}    readb r1\n    halt\n")).expect("load failed");
        let mut input = FailingInput;
        let mut output: Vec<u8> = Vec::new();
        let outcome = execute_io(&asm, &ExecOptions::default(), &mut input, &mut output);
        assert_eq!(outcome.status, Status::RuntimeError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.category, ErrorCategory::Runtime);
        assert_eq!(error.kind, "io-error");
        assert_eq!(error.steps, 1);
    }

    #[test]
    fn writeb_writes_raw_bytes_without_newline() {
        let (outcome, output) = run_io(
            &format!("{IO_HEADER}    movn 65, r1\n    writeb r1\n    movn 10, r2\n    writeb r2\n    movn 66, r3\n    writeb r3\n    halt\n"),
            b"",
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(output, vec![65, 10, 66]);
    }

    #[test]
    fn writeb_boundary_bytes_zero_and_255_are_legal() {
        let (outcome, output) = run_io(
            &format!("{IO_HEADER}    movn 0, r1\n    writeb r1\n    movn 255, r2\n    writeb r2\n    halt\n"),
            b"",
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(output, vec![0, 255]);
    }

    #[test]
    fn writeb_rejects_bytes_out_of_range() {
        for value in [256, -1, 1000] {
            let (outcome, _) = run_io(
                &format!("{IO_HEADER}    movn {value}, r1\n    writeb r1\n    halt\n"),
                b"",
            );
            assert_eq!(
                outcome.status,
                Status::RuntimeError,
                "writeb {value} should fail"
            );
            let error = outcome.error.expect("missing error");
            assert_eq!(error.kind, "byte-out-of-range", "writeb {value}");
            assert_eq!(error.category, ErrorCategory::Runtime);
            assert_eq!(error.steps, 2);
        }
    }

    #[test]
    fn writeb_uninitialized_register_is_target_error() {
        let (outcome, _) = run_io(&format!("{IO_HEADER}    writeb r7\n    halt\n"), b"");
        assert_eq!(outcome.status, Status::TargetError);
        assert_eq!(
            outcome.error.expect("missing error").kind,
            "uninitialized-register"
        );
    }

    struct FailingOutput;

    impl ByteOutput for FailingOutput {
        fn write_byte(&mut self, _byte: u8) -> Result<(), String> {
            Err("output failure".to_string())
        }
    }

    /// 写入缓冲成功、flush 失败的输出通道。
    struct FailingFlushOutput {
        bytes: Vec<u8>,
    }

    impl ByteOutput for FailingFlushOutput {
        fn write_byte(&mut self, byte: u8) -> Result<(), String> {
            self.bytes.push(byte);
            Ok(())
        }

        fn flush(&mut self) -> Result<(), String> {
            Err("flush failure".to_string())
        }
    }

    #[test]
    fn flush_failure_after_halt_is_io_error_runtime_error() {
        // writeb 字节已写入缓冲，halt 返回前的 flush 失败不得报告成功。
        let source = format!(
            "{IO_HEADER}    movn 7, r1\n    store r1, [v1]\n    movn 65, r2\n    writeb r2\n    halt\n"
        );
        let asm = parse_assembly(&source).expect("load failed");
        let mut input = std::io::Cursor::new(Vec::new());
        let mut output = FailingFlushOutput { bytes: Vec::new() };
        let outcome = execute_io(&asm, &ExecOptions::default(), &mut input, &mut output);
        assert_eq!(output.bytes, vec![65]);
        assert_eq!(outcome.status, Status::RuntimeError);
        assert_eq!(outcome.steps, 5);
        assert_eq!(
            outcome.variables,
            vec![
                ("v1".to_string(), 7),
                ("v2".to_string(), 0),
                ("v3".to_string(), 0)
            ]
        );
        let error = outcome.error.expect("missing error");
        assert_eq!(error.category, ErrorCategory::Runtime);
        assert_eq!(error.kind, "io-error");
        assert!(
            error.message.contains("flush failure"),
            "got '{}'",
            error.message
        );
        assert_eq!(error.steps, 5);
        // 错误定位在 halt 指令处。
        assert_eq!(error.asm_line, 10);
        assert_eq!(
            error.asm_index,
            parse_assembly(&source).expect("load failed").entry_point() + 5
        );
    }

    #[test]
    fn flush_failure_does_not_mask_existing_error() {
        // 执行已出错（除零）时保留原错误，flush 仍被尽力执行。
        struct CountingOutput {
            bytes: Vec<u8>,
            flushed: bool,
        }
        impl ByteOutput for CountingOutput {
            fn write_byte(&mut self, byte: u8) -> Result<(), String> {
                self.bytes.push(byte);
                Ok(())
            }
            fn flush(&mut self) -> Result<(), String> {
                self.flushed = true;
                Err("flush failure".to_string())
            }
        }
        let source = format!(
            "{IO_HEADER}    movn 65, r1\n    writeb r1\n    movn 1, r2\n    movn 0, r3\n    div r2, r3, r4\n    halt\n"
        );
        let asm = parse_assembly(&source).expect("load failed");
        let mut input = std::io::Cursor::new(Vec::new());
        let mut output = CountingOutput {
            bytes: Vec::new(),
            flushed: false,
        };
        let outcome = execute_io(&asm, &ExecOptions::default(), &mut input, &mut output);
        assert!(output.flushed);
        assert_eq!(outcome.status, Status::RuntimeError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.kind, "divide-by-zero");
        assert_eq!(error.steps, 5);
    }

    #[test]
    fn successful_flush_keeps_ok_status() {
        // 对照：flush 成功时保持 ok，halt 位置被记录。
        let source = format!("{IO_HEADER}    movn 65, r1\n    writeb r1\n    halt\n");
        let asm = parse_assembly(&source).expect("load failed");
        let mut input = std::io::Cursor::new(Vec::new());
        let mut output: Vec<u8> = Vec::new();
        let outcome = execute_io(&asm, &ExecOptions::default(), &mut input, &mut output);
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(output, vec![65]);
        assert_eq!(outcome.error, None);
        assert_eq!(outcome.halt_location, Some((3, 8)));
    }

    #[test]
    fn writeb_failure_is_io_error_runtime_error() {
        let asm = parse_assembly(&format!(
            "{IO_HEADER}    movn 65, r1\n    writeb r1\n    halt\n"
        ))
        .expect("load failed");
        let mut input = std::io::Cursor::new(Vec::new());
        let mut output = FailingOutput;
        let outcome = execute_io(&asm, &ExecOptions::default(), &mut input, &mut output);
        assert_eq!(outcome.status, Status::RuntimeError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.kind, "io-error");
        assert_eq!(error.steps, 2);
    }

    #[test]
    fn printi_and_printb_route_through_the_same_output_channel() {
        let (outcome, output) = run_io(
            &format!(
                "{IO_HEADER}    movn 65, r1\n    writeb r1\n    movn 7, r2\n    printi r2\n    movn 1, r3\n    printb r3\n    halt\n"
            ),
            b"",
        );
        assert_eq!(outcome.status, Status::Ok);
        // writeb 的原始字节与 printi/printb 的文本按执行顺序交织，无额外换行。
        assert_eq!(output, b"A7\ntrue\n".to_vec());
    }

    #[test]
    fn mstore_mload_roundtrip_and_zero_initialization() {
        // 未写入的单元读出 0；写入后可原样读回。
        let (outcome, _) = run_io(
            &format!(
                "{IO_HEADER}    movn 3, r1\n    mload r1, r2\n    store r2, [v1]\n    movn 42, r3\n    mstore r3, r1\n    mload r1, r4\n    store r4, [v2]\n    halt\n"
            ),
            b"",
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 0));
        assert_eq!(outcome.variables[1], ("v2".to_string(), 42));
    }

    #[test]
    fn memory_supports_computed_addresses() {
        // 地址由算术指令算出：base 2 + 偏移 3 = 5。
        let (outcome, _) = run_io(
            &format!(
                "{IO_HEADER}    movn 2, r1\n    movn 3, r2\n    add r1, r2, r3\n    movn 7, r4\n    mstore r4, r3\n    mload r3, r5\n    store r5, [v1]\n    halt\n"
            ),
            b"",
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 7));
    }

    #[test]
    fn negative_memory_address_is_runtime_error() {
        let (outcome, _) = run_io(
            &format!("{IO_HEADER}    movn -1, r1\n    mload r1, r2\n    halt\n"),
            b"",
        );
        assert_eq!(outcome.status, Status::RuntimeError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.kind, "negative-address");
        assert_eq!(error.category, ErrorCategory::Runtime);
        assert_eq!(error.steps, 2);
    }

    #[test]
    fn mstore_negative_address_is_runtime_error() {
        let (outcome, _) = run_io(
            &format!("{IO_HEADER}    movn 9, r1\n    movn -5, r2\n    mstore r1, r2\n    halt\n"),
            b"",
        );
        assert_eq!(outcome.status, Status::RuntimeError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.kind, "negative-address");
    }

    #[test]
    fn out_of_bounds_memory_access_is_runtime_error() {
        // 内存 8 个单元，有效地址 0..=7；地址 8 越界。
        for body in ["mload r1, r2", "mstore r2, r1"] {
            let (outcome, _) = run_io_with_memory(
                &format!("{IO_HEADER}    movn 8, r1\n    movn 1, r2\n    {body}\n    halt\n"),
                b"",
                8,
            );
            assert_eq!(
                outcome.status,
                Status::RuntimeError,
                "{body} at address 8 should fail"
            );
            let error = outcome.error.expect("missing error");
            assert_eq!(error.kind, "address-out-of-bounds", "{body}");
            assert_eq!(error.category, ErrorCategory::Runtime);
            assert_eq!(error.steps, 3);
        }
    }

    #[test]
    fn last_word_of_sized_memory_is_addressable() {
        // 显式指定 1_048_576 个单元时，最高有效地址为 1_048_575。
        let (outcome, _) = run_io_with_memory(
            &format!(
                "{IO_HEADER}    movn 1048575, r1\n    movn 11, r2\n    mstore r2, r1\n    mload r1, r3\n    store r3, [v1]\n    halt\n"
            ),
            b"",
            1_048_576,
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 11));
    }

    #[test]
    fn default_resource_constants_are_unified() {
        // 库默认与 CLI 默认共用同一组常量（64 MiB 内存、10^9 步）。
        let options = ExecOptions::default();
        assert_eq!(options.memory_words, DEFAULT_MEMORY_WORDS);
        assert_eq!(options.memory_words, 16_777_216);
        assert_eq!(options.max_steps, crate::assembly::DEFAULT_MAX_STEPS);
        assert_eq!(options.max_steps, 1_000_000_000);
    }

    #[test]
    fn successful_memory_access_preserves_steps() {
        let (outcome, _) = run_io(
            &format!(
                "{IO_HEADER}    movn 5, r1\n    store r1, [v1]\n    movn 0, r2\n    mload r2, r3\n    store r3, [v2]\n    halt\n"
            ),
            b"",
        );
        assert_eq!(outcome.status, Status::Ok);
        // 成功执行的 mload（地址 0 零初始化）把 0 存入 v2，且步数为 6。
        assert_eq!(outcome.variables[1], ("v2".to_string(), 0));
        assert_eq!(outcome.steps, 6);
    }

    #[test]
    fn memory_allocation_validation() {
        assert!(Memory::try_new(0).is_err());
        let memory = Memory::try_new(4).expect("allocation failed");
        assert_eq!(memory.words(), 4);
        let default_memory = Memory::try_new(DEFAULT_MEMORY_WORDS).expect("allocation failed");
        assert_eq!(default_memory.words(), DEFAULT_MEMORY_WORDS);
    }

    #[test]
    fn execute_io_rejects_zero_memory_words_without_running() {
        let asm = parse_assembly(&format!("{IO_HEADER}    halt\n")).expect("load failed");
        let mut input = std::io::Cursor::new(Vec::new());
        let mut output: Vec<u8> = Vec::new();
        let options = ExecOptions {
            memory_words: 0,
            ..ExecOptions::default()
        };
        let outcome = execute_io(&asm, &options, &mut input, &mut output);
        assert_eq!(outcome.status, Status::TargetError);
        assert_eq!(outcome.steps, 0);
        assert_eq!(
            outcome.error.expect("missing error").kind,
            "memory-allocation-failed"
        );
    }

    #[test]
    fn new_instructions_are_recorded_in_trace() {
        let asm = parse_assembly(&format!(
            "{IO_HEADER}    movn 2, r1\n    mstore r1, r1\n    mload r1, r2\n    readb r3\n    writeb r1\n    halt\n"
        ))
        .expect("load failed");
        let mut input = std::io::Cursor::new(vec![88u8]);
        let mut output: Vec<u8> = Vec::new();
        let outcome = execute_io(
            &asm,
            &ExecOptions {
                collect_trace: true,
                ..ExecOptions::default()
            },
            &mut input,
            &mut output,
        );
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.steps, 6);
        let opcodes: Vec<&str> = outcome.trace.iter().map(|event| event.opcode).collect();
        assert_eq!(
            opcodes,
            vec!["movn", "mstore", "mload", "readb", "writeb", "halt"]
        );
        // 步数连续且 1 起始。
        for (index, event) in outcome.trace.iter().enumerate() {
            assert_eq!(event.step, index as u64 + 1);
        }
        // mstore 记录内存地址，mload/readb 记录目标寄存器。
        assert_eq!(outcome.trace[1].written_memory, Some(2));
        assert_eq!(outcome.trace[1].value, Some(2));
        assert_eq!(outcome.trace[2].written_register, Some(2));
        assert_eq!(outcome.trace[2].value, Some(2));
        assert_eq!(outcome.trace[3].written_register, Some(3));
        assert_eq!(outcome.trace[3].value, Some(88));
        assert_eq!(output, vec![2]);
    }

    #[test]
    fn new_instruction_faults_report_source_position() {
        // 错误定位信息携带目标文件行号。
        let source = format!("{IO_HEADER}    movn -1, r1\n    mload r1, r2\n    halt\n");
        let (outcome, _) = run_io(&source, b"");
        assert_eq!(outcome.status, Status::RuntimeError);
        let error = outcome.error.expect("missing error");
        assert_eq!(error.kind, "negative-address");
        assert!(error.asm_line >= 6);
        let asm = parse_assembly(&source).expect("load failed");
        assert_eq!(error.asm_index, asm.entry_point() + 2);
        assert_eq!(error.asm_line, 7);
    }
}
