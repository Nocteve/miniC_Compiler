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

use crate::assembly::{Assembly, Entry, Instr};
use std::collections::HashMap;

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
    /// 修改后的值。
    pub value: Option<i32>,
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
}

/// 执行参数。
#[derive(Debug, Clone, Copy)]
pub struct ExecOptions {
    pub max_steps: u64,
    /// 是否记录执行轨迹。
    pub collect_trace: bool,
}

impl Default for ExecOptions {
    fn default() -> Self {
        ExecOptions {
            max_steps: crate::assembly::DEFAULT_MAX_STEPS,
            collect_trace: false,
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

/// 执行目标程序，返回执行状态、最终变量值、错误与可选轨迹。
pub fn execute(assembly: &Assembly, options: ExecOptions) -> ExecOutcome {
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
                };
            }};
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
                println!("{v}");
            }
            Instr::Printb(src) => {
                let v = read_reg!(*src);
                println!("{}", if v != 0 { "true" } else { "false" });
            }
            Instr::Halt => {
                if options.collect_trace {
                    trace.push(TraceEvent {
                        step: steps,
                        asm_index,
                        opcode: "halt",
                        written_register: None,
                        written_variable: None,
                        value: None,
                    });
                }
                return ExecOutcome {
                    status: Status::Ok,
                    steps,
                    variables: final_variables(assembly, &variables),
                    error: None,
                    trace,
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

#[cfg(test)]
mod tests {
    use super::*;
    use crate::assembly::parse_assembly;

    fn run(source: &str) -> ExecOutcome {
        let asm = parse_assembly(source).expect("load failed");
        execute(&asm, ExecOptions::default())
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
                collect_trace: false,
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
}
