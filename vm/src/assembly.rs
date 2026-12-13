//! 目标文件（`.target cminus-reg-v1`）解析与加载期检查。
//!
//! 依据《寄存器目标指令集与虚拟机规格说明书》第 3、7 章：
//! - 第一条非空、非注释内容必须是 `.target cminus-reg-v1`；
//! - `.int` 声明位于指令区之前，存储单元初始值为 0；
//! - `main:` 是程序入口，必须且只能定义一次；
//! - 标号独占一行并以冒号结尾，标号不占用执行步数；
//! - 加载期检查：目标机标识、指令与操作数格式、变量与标号重复定义、
//!   跳转目标与变量是否已定义、寄存器编号与立即数有效性、
//!   程序是否包含入口和 `halt`。
//!
//! 加载错误的行号为 1 起始的目标文件行号。

use std::collections::{HashMap, HashSet};

/// 支持的目标机标识。
pub const TARGET_ID: &str = "cminus-reg-v1";

/// 默认最大执行步数。
pub const DEFAULT_MAX_STEPS: u64 = 1_000_000_000;

/// 解析后的单条可执行指令（跳转目标已解析为条目下标）。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Instr {
    /// movn n, r
    Movn(i32, u32),
    /// mov r1, r2
    Mov(u32, u32),
    /// load [x], r
    Load(String, u32),
    /// store r, [x]
    Store(u32, String),
    Add(u32, u32, u32),
    Sub(u32, u32, u32),
    Times(u32, u32, u32),
    Div(u32, u32, u32),
    Lt(u32, u32, u32),
    Gt(u32, u32, u32),
    Le(u32, u32, u32),
    Ge(u32, u32, u32),
    Eq(u32, u32, u32),
    Ne(u32, u32, u32),
    /// neg r1, r2
    Neg(u32, u32),
    /// not r1, r2
    Not(u32, u32),
    /// jmp L（目标为条目下标）
    Jmp(usize),
    /// cjmp r, L1, L2（目标为条目下标）
    Cjmp(u32, usize, usize),
    /// printi r（课件兼容）
    Printi(u32),
    /// printb r（课件兼容）
    Printb(u32),
    /// readb r（从 stdin 读入一个字节，EOF 写 -1）
    Readb(u32),
    /// writeb r（向 stdout 原样写出一个字节，不追加换行）
    Writeb(u32),
    /// mload rAddr, rDst（按字地址从线性内存读 int32）
    Mload(u32, u32),
    /// mstore rValue, rAddr（按字地址向线性内存写 int32）
    Mstore(u32, u32),
    /// halt
    Halt,
}

impl Instr {
    /// 指令助记符（用于轨迹与错误报告）。
    pub fn mnemonic(&self) -> &'static str {
        match self {
            Instr::Movn(..) => "movn",
            Instr::Mov(..) => "mov",
            Instr::Load(..) => "load",
            Instr::Store(..) => "store",
            Instr::Add(..) => "add",
            Instr::Sub(..) => "sub",
            Instr::Times(..) => "times",
            Instr::Div(..) => "div",
            Instr::Lt(..) => "lt",
            Instr::Gt(..) => "gt",
            Instr::Le(..) => "le",
            Instr::Ge(..) => "ge",
            Instr::Eq(..) => "eq",
            Instr::Ne(..) => "ne",
            Instr::Neg(..) => "neg",
            Instr::Not(..) => "not",
            Instr::Jmp(..) => "jmp",
            Instr::Cjmp(..) => "cjmp",
            Instr::Printi(..) => "printi",
            Instr::Printb(..) => "printb",
            Instr::Readb(..) => "readb",
            Instr::Writeb(..) => "writeb",
            Instr::Mload(..) => "mload",
            Instr::Mstore(..) => "mstore",
            Instr::Halt => "halt",
        }
    }
}

/// 目标文件条目：标号定义或可执行指令。
/// 条目标下标与编译器映射文件中的 `asm_index` 一一对应。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Entry {
    /// 标号定义（L:），不占用执行步数。
    Label(String),
    /// 可执行指令。
    Instr(Instr),
}

/// 解析并检查通过的目标程序。
#[derive(Debug, Clone)]
pub struct Assembly {
    /// 顺序条目（标号与指令交错，下标即 asm_index）。
    pub entries: Vec<Entry>,
    /// 每个条目在目标文件中的 1 起始行号。
    pub entry_lines: Vec<usize>,
    /// 标号名 → 条目下标。
    pub labels: HashMap<String, usize>,
    /// `.int` 声明的存储单元（声明顺序，即最终变量的输出顺序）。
    pub variables: Vec<String>,
}

impl Assembly {
    /// 入口 `main` 的条目下标（加载检查保证存在）。
    pub fn entry_point(&self) -> usize {
        self.labels["main"]
    }

    /// 程序是否包含至少一条 `halt`。
    pub fn has_halt(&self) -> bool {
        self.entries
            .iter()
            .any(|entry| matches!(entry, Entry::Instr(Instr::Halt)))
    }
}

/// 加载期错误。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LoadError {
    /// 目标文件中出错行的 1 起始行号（0 表示与具体行无关）。
    pub line: usize,
    pub message: String,
}

impl LoadError {
    fn at(line: usize, message: impl Into<String>) -> LoadError {
        LoadError {
            line,
            message: message.into(),
        }
    }
}

impl std::fmt::Display for LoadError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        if self.line > 0 {
            write!(f, "line {}: {}", self.line, self.message)
        } else {
            write!(f, "{}", self.message)
        }
    }
}

impl std::error::Error for LoadError {}

pub(crate) fn is_identifier(text: &str) -> bool {
    let mut chars = text.chars();
    match chars.next() {
        Some(ch) if ch.is_ascii_alphabetic() || ch == '_' => {}
        _ => return false,
    }
    chars.all(|ch| ch.is_ascii_alphanumeric() || ch == '_')
}

fn parse_register(text: &str, line: usize) -> Result<u32, LoadError> {
    let digits = text
        .strip_prefix('r')
        .ok_or_else(|| LoadError::at(line, format!("expected register, got '{text}'")))?;
    if digits.is_empty() || !digits.chars().all(|ch| ch.is_ascii_digit()) {
        return Err(LoadError::at(line, format!("invalid register '{text}'")));
    }
    let number: u32 = digits
        .parse()
        .map_err(|_| LoadError::at(line, format!("invalid register '{text}'")))?;
    if number == 0 {
        return Err(LoadError::at(
            line,
            "register numbers start at r1 (r0 is invalid)",
        ));
    }
    Ok(number)
}

fn parse_immediate(text: &str, line: usize) -> Result<i32, LoadError> {
    let value: i64 = text
        .parse()
        .map_err(|_| LoadError::at(line, format!("invalid immediate '{text}'")))?;
    i32::try_from(value)
        .map_err(|_| LoadError::at(line, format!("immediate out of 32-bit range: '{text}'")))
}

fn parse_bracketed(text: &str, line: usize) -> Result<String, LoadError> {
    let inner = text
        .strip_prefix('[')
        .and_then(|rest| rest.strip_suffix(']'))
        .ok_or_else(|| LoadError::at(line, format!("expected [variable], got '{text}'")))?;
    if !is_identifier(inner) {
        return Err(LoadError::at(
            line,
            format!("invalid variable name '{inner}'"),
        ));
    }
    Ok(inner.to_string())
}

/// 指令助记符后是否带有空白分隔（防止 ".intv1"、"movn1" 之类被误拆）。
fn has_operand_separator(text: &str) -> bool {
    text.chars().next().is_some_and(|ch| ch.is_whitespace())
}

fn split_operands(text: &str) -> Vec<String> {
    text.split(',')
        .map(|part| part.trim().to_string())
        .filter(|part| !part.is_empty())
        .collect()
}

/// 解析单条指令；跳转目标在加载阶段末尾统一解析为条目下标。
fn parse_instruction(
    mnemonic: &str,
    raw_operands: &[String],
    line: usize,
) -> Result<Instr, LoadError> {
    use Instr::*;
    let expect_count = |count: usize| -> Result<(), LoadError> {
        if raw_operands.len() != count {
            Err(LoadError::at(
                line,
                format!(
                    "instruction '{mnemonic}' expects {count} operand(s), got {}",
                    raw_operands.len()
                ),
            ))
        } else {
            Ok(())
        }
    };
    match mnemonic {
        "movn" => {
            expect_count(2)?;
            let value = parse_immediate(&raw_operands[0], line)?;
            let reg = parse_register(&raw_operands[1], line)?;
            Ok(Movn(value, reg))
        }
        "mov" => {
            expect_count(2)?;
            Ok(Mov(
                parse_register(&raw_operands[0], line)?,
                parse_register(&raw_operands[1], line)?,
            ))
        }
        "load" => {
            expect_count(2)?;
            Ok(Load(
                parse_bracketed(&raw_operands[0], line)?,
                parse_register(&raw_operands[1], line)?,
            ))
        }
        "store" => {
            expect_count(2)?;
            Ok(Store(
                parse_register(&raw_operands[0], line)?,
                parse_bracketed(&raw_operands[1], line)?,
            ))
        }
        "add" | "sub" | "times" | "div" | "lt" | "gt" | "le" | "ge" | "eq" | "ne" => {
            expect_count(3)?;
            let a = parse_register(&raw_operands[0], line)?;
            let b = parse_register(&raw_operands[1], line)?;
            let c = parse_register(&raw_operands[2], line)?;
            Ok(match mnemonic {
                "add" => Add(a, b, c),
                "sub" => Sub(a, b, c),
                "times" => Times(a, b, c),
                "div" => Div(a, b, c),
                "lt" => Lt(a, b, c),
                "gt" => Gt(a, b, c),
                "le" => Le(a, b, c),
                "ge" => Ge(a, b, c),
                "eq" => Eq(a, b, c),
                "ne" => Ne(a, b, c),
                _ => unreachable!(),
            })
        }
        "neg" | "not" => {
            expect_count(2)?;
            let a = parse_register(&raw_operands[0], line)?;
            let b = parse_register(&raw_operands[1], line)?;
            Ok(if mnemonic == "neg" {
                Neg(a, b)
            } else {
                Not(a, b)
            })
        }
        "jmp" => {
            expect_count(1)?;
            Ok(Jmp(usize::MAX)) // 占位，加载阶段统一解析标号
        }
        "cjmp" => {
            expect_count(3)?;
            let cond = parse_register(&raw_operands[0], line)?;
            Ok(Cjmp(cond, usize::MAX, usize::MAX)) // 占位，同上
        }
        "printi" => {
            expect_count(1)?;
            Ok(Printi(parse_register(&raw_operands[0], line)?))
        }
        "printb" => {
            expect_count(1)?;
            Ok(Printb(parse_register(&raw_operands[0], line)?))
        }
        "readb" => {
            expect_count(1)?;
            Ok(Readb(parse_register(&raw_operands[0], line)?))
        }
        "writeb" => {
            expect_count(1)?;
            Ok(Writeb(parse_register(&raw_operands[0], line)?))
        }
        "mload" => {
            expect_count(2)?;
            Ok(Mload(
                parse_register(&raw_operands[0], line)?,
                parse_register(&raw_operands[1], line)?,
            ))
        }
        "mstore" => {
            expect_count(2)?;
            Ok(Mstore(
                parse_register(&raw_operands[0], line)?,
                parse_register(&raw_operands[1], line)?,
            ))
        }
        "halt" => {
            expect_count(0)?;
            Ok(Halt)
        }
        _ => Err(LoadError::at(
            line,
            format!("unknown instruction '{mnemonic}'"),
        )),
    }
}

/// 解析目标文件并完成全部加载期检查。
pub fn parse_assembly(source: &str) -> Result<Assembly, LoadError> {
    let mut entries: Vec<Entry> = Vec::new();
    let mut entry_lines: Vec<usize> = Vec::new();
    let mut labels: HashMap<String, usize> = HashMap::new();
    let mut variables: Vec<String> = Vec::new();
    let mut variable_set: HashSet<String> = HashSet::new();

    let mut pending_jumps: Vec<(String, usize)> = Vec::new(); // (标号, 条目下标)
    let mut pending_cjmps: Vec<(String, String, usize)> = Vec::new();
    let mut var_references: Vec<(String, usize)> = Vec::new(); // (变量, 条目下标)

    let mut seen_target = false;
    let mut in_declaration_area = true;
    let mut main_count = 0usize;
    let mut halt_count = 0usize;

    for (line_index, raw_line) in source.lines().enumerate() {
        let line_no = line_index + 1;
        // 支持整行注释；操作数中不会出现 '#'，因此同时容忍行尾注释。
        let content = match raw_line.find('#') {
            Some(pos) => &raw_line[..pos],
            None => raw_line,
        };
        let text = content.trim();
        if text.is_empty() {
            continue;
        }

        if !seen_target {
            match text.strip_prefix(".target") {
                Some(rest) if has_operand_separator(rest) || rest.is_empty() => {
                    let id = rest.trim();
                    if id != TARGET_ID {
                        return Err(LoadError::at(
                            line_no,
                            format!("unsupported target '{id}' (expected '{TARGET_ID}')"),
                        ));
                    }
                    seen_target = true;
                    continue;
                }
                _ => {
                    return Err(LoadError::at(
                        line_no,
                        "first non-empty, non-comment line must be '.target cminus-reg-v1'",
                    ));
                }
            }
        }

        if let Some(rest) = text.strip_prefix(".int") {
            if !(has_operand_separator(rest) || rest.is_empty()) {
                return Err(LoadError::at(
                    line_no,
                    format!("unknown directive '{text}'"),
                ));
            }
            if !in_declaration_area {
                return Err(LoadError::at(
                    line_no,
                    ".int declarations must appear before the instruction area",
                ));
            }
            let name = rest.trim();
            if !is_identifier(name) {
                return Err(LoadError::at(
                    line_no,
                    format!("invalid variable name '{name}'"),
                ));
            }
            if !variable_set.insert(name.to_string()) {
                return Err(LoadError::at(
                    line_no,
                    format!("duplicate variable declaration '{name}'"),
                ));
            }
            variables.push(name.to_string());
            continue;
        }

        if text.starts_with('.') {
            return Err(LoadError::at(
                line_no,
                format!("unknown directive '{text}'"),
            ));
        }
        in_declaration_area = false;

        // 标号定义：整行以冒号结尾且不包含空白（标号独占一行）。
        if text.ends_with(':') && !text.chars().any(|ch| ch.is_whitespace()) {
            let name = &text[..text.len() - 1];
            if !is_identifier(name) {
                return Err(LoadError::at(
                    line_no,
                    format!("invalid label name '{name}'"),
                ));
            }
            if labels.contains_key(name) {
                return Err(LoadError::at(line_no, format!("duplicate label '{name}'")));
            }
            labels.insert(name.to_string(), entries.len());
            entries.push(Entry::Label(name.to_string()));
            entry_lines.push(line_no);
            if name == "main" {
                main_count += 1;
            }
            continue;
        }

        // 指令行：助记符 + 逗号分隔操作数。
        let (mnemonic, operand_text) = match text.find(|ch: char| ch.is_whitespace()) {
            Some(pos) => (&text[..pos], text[pos..].trim()),
            None => (text, ""),
        };
        let raw_operands = split_operands(operand_text);
        let entry_index = entries.len();
        let instr = parse_instruction(mnemonic, &raw_operands, line_no)?;
        if matches!(instr, Instr::Halt) {
            halt_count += 1;
        }
        if let Instr::Jmp(_) = instr {
            if !is_identifier(&raw_operands[0]) {
                return Err(LoadError::at(
                    line_no,
                    format!("invalid jump target '{}'", raw_operands[0]),
                ));
            }
            pending_jumps.push((raw_operands[0].clone(), entry_index));
        }
        if let Instr::Cjmp(_, _, _) = instr {
            for target in [&raw_operands[1], &raw_operands[2]] {
                if !is_identifier(target) {
                    return Err(LoadError::at(
                        line_no,
                        format!("invalid jump target '{target}'"),
                    ));
                }
            }
            pending_cjmps.push((
                raw_operands[1].clone(),
                raw_operands[2].clone(),
                entry_index,
            ));
        }
        for operand in &raw_operands {
            if operand.starts_with('[') {
                var_references.push((parse_bracketed(operand, line_no)?, entry_index));
            }
        }
        entries.push(Entry::Instr(instr));
        entry_lines.push(line_no);
    }

    if !seen_target {
        return Err(LoadError::at(
            0,
            "missing '.target cminus-reg-v1' directive",
        ));
    }
    if main_count == 0 {
        return Err(LoadError::at(0, "missing entry label 'main'"));
    }
    if main_count > 1 {
        return Err(LoadError::at(
            0,
            "label 'main' must be defined exactly once",
        ));
    }
    if halt_count == 0 {
        return Err(LoadError::at(
            0,
            "program must contain at least one 'halt' instruction",
        ));
    }

    // 跳转目标检查。
    for (target, entry_index) in &pending_jumps {
        if !labels.contains_key(target) {
            return Err(LoadError::at(
                entry_lines[*entry_index],
                format!("undefined jump target '{target}'"),
            ));
        }
    }
    for (target_true, target_false, entry_index) in &pending_cjmps {
        for target in [target_true, target_false] {
            if !labels.contains_key(target) {
                return Err(LoadError::at(
                    entry_lines[*entry_index],
                    format!("undefined jump target '{target}'"),
                ));
            }
        }
    }
    // 变量引用检查。
    for (name, entry_index) in &var_references {
        if !variable_set.contains(name) {
            return Err(LoadError::at(
                entry_lines[*entry_index],
                format!("undefined variable '{name}'"),
            ));
        }
    }

    // 标号解析为条目下标。
    for (target, entry_index) in &pending_jumps {
        let label_index = labels[target];
        match &mut entries[*entry_index] {
            Entry::Instr(Instr::Jmp(slot)) => *slot = label_index,
            _ => unreachable!(),
        }
    }
    for (target_true, target_false, entry_index) in &pending_cjmps {
        let true_index = labels[target_true];
        let false_index = labels[target_false];
        match &mut entries[*entry_index] {
            Entry::Instr(Instr::Cjmp(_, slot_true, slot_false)) => {
                *slot_true = true_index;
                *slot_false = false_index;
            }
            _ => unreachable!(),
        }
    }

    Ok(Assembly {
        entries,
        entry_lines,
        labels,
        variables,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_minimal_program() {
        let asm = parse_assembly(
            ".target cminus-reg-v1\n\n.int v1\n\nmain:\n    movn 3, r1\n    store r1, [v1]\n    halt\n",
        )
        .expect("parse failed");
        assert_eq!(
            asm.entries[asm.entry_point() + 1],
            Entry::Instr(Instr::Movn(3, 1))
        );
        assert_eq!(asm.variables, vec!["v1".to_string()]);
        assert!(asm.has_halt());
    }

    #[test]
    fn resolves_jump_targets() {
        let asm = parse_assembly(
            ".target cminus-reg-v1\nmain:\n    movn 1, r1\n    cjmp r1, L1, L2\nL1:\n    jmp L3\nL2:\n    jmp L3\nL3:\n    halt\n",
        )
        .expect("parse failed");
        let cjmp_index = asm
            .entries
            .iter()
            .position(|entry| matches!(entry, Entry::Instr(Instr::Cjmp(..))))
            .expect("cjmp not found");
        match &asm.entries[cjmp_index] {
            Entry::Instr(Instr::Cjmp(_, t, f)) => {
                assert!(matches!(asm.entries[*t], Entry::Label(ref n) if n == "L1"));
                assert!(matches!(asm.entries[*f], Entry::Label(ref n) if n == "L2"));
            }
            _ => unreachable!(),
        }
    }

    #[test]
    fn rejects_wrong_target() {
        let error = parse_assembly(".target cminus-stack-v1\nmain:\n    halt\n").unwrap_err();
        assert!(error.message.contains("unsupported target"));
    }

    #[test]
    fn rejects_missing_target_directive() {
        let error = parse_assembly("main:\n    halt\n").unwrap_err();
        assert!(error.message.contains("first non-empty"));
    }

    #[test]
    fn rejects_missing_main() {
        let error = parse_assembly(".target cminus-reg-v1\nL1:\n    halt\n").unwrap_err();
        assert!(error.message.contains("missing entry label"));
    }

    #[test]
    fn rejects_duplicate_main() {
        let error = parse_assembly(".target cminus-reg-v1\nmain:\nmain:\n    halt\n").unwrap_err();
        assert!(error.message.contains("duplicate label"));
    }

    #[test]
    fn rejects_missing_halt() {
        let error = parse_assembly(".target cminus-reg-v1\nmain:\n    movn 1, r1\n").unwrap_err();
        assert!(error.message.contains("halt"));
    }

    #[test]
    fn rejects_duplicate_variable() {
        let error = parse_assembly(".target cminus-reg-v1\n.int v1\n.int v1\nmain:\n    halt\n")
            .unwrap_err();
        assert!(error.message.contains("duplicate variable"));
    }

    #[test]
    fn rejects_late_variable_declaration() {
        let error =
            parse_assembly(".target cminus-reg-v1\nmain:\n    movn 1, r1\n.int v1\n    halt\n")
                .unwrap_err();
        assert!(error.message.contains("before the instruction area"));
    }

    #[test]
    fn rejects_undefined_jump_target() {
        let error = parse_assembly(".target cminus-reg-v1\nmain:\n    jmp nowhere\n    halt\n")
            .unwrap_err();
        assert!(error.message.contains("undefined jump target"));
        assert!(error.line >= 3);
    }

    #[test]
    fn rejects_undefined_variable() {
        let error = parse_assembly(".target cminus-reg-v1\nmain:\n    load [v9], r1\n    halt\n")
            .unwrap_err();
        assert!(error.message.contains("undefined variable"));
    }

    #[test]
    fn rejects_unknown_instruction() {
        let error = parse_assembly(".target cminus-reg-v1\nmain:\n    frobnicate r1\n    halt\n")
            .unwrap_err();
        assert!(error.message.contains("unknown instruction"));
    }

    #[test]
    fn rejects_unknown_directive() {
        let error =
            parse_assembly(".target cminus-reg-v1\n.intx v1\nmain:\n    halt\n").unwrap_err();
        assert!(error.message.contains("unknown directive"));
    }

    #[test]
    fn rejects_register_zero() {
        let error =
            parse_assembly(".target cminus-reg-v1\nmain:\n    movn 1, r0\n    halt\n").unwrap_err();
        assert!(error.message.contains("r0"));
    }

    #[test]
    fn rejects_bad_register_name() {
        let error =
            parse_assembly(".target cminus-reg-v1\nmain:\n    movn 1, rx\n    halt\n").unwrap_err();
        assert!(error.message.contains("invalid register"));
    }

    #[test]
    fn rejects_immediate_out_of_range() {
        let error =
            parse_assembly(".target cminus-reg-v1\nmain:\n    movn 2147483648, r1\n    halt\n")
                .unwrap_err();
        assert!(error.message.contains("32-bit range"));
    }

    #[test]
    fn rejects_wrong_operand_count() {
        let error =
            parse_assembly(".target cminus-reg-v1\nmain:\n    add r1, r2\n    halt\n").unwrap_err();
        assert!(error.message.contains("expects 3 operand"));
    }

    #[test]
    fn supports_comments_and_blank_lines() {
        let asm = parse_assembly(
            "# leading comment\n.target cminus-reg-v1\n# another\n\n.int v1 # trailing\nmain:\n    movn 1, r1 # set r1\n    halt\n",
        )
        .expect("parse failed");
        assert_eq!(asm.variables.len(), 1);
    }

    #[test]
    fn parses_io_and_memory_instructions() {
        let asm = parse_assembly(
            ".target cminus-reg-v1\nmain:\n    readb r1\n    writeb r1\n    mload r2, r3\n    mstore r3, r2\n    halt\n",
        )
        .expect("parse failed");
        let instrs: Vec<&Instr> = asm
            .entries
            .iter()
            .filter_map(|entry| match entry {
                Entry::Instr(instr) => Some(instr),
                Entry::Label(_) => None,
            })
            .collect();
        assert_eq!(
            instrs,
            vec![
                &Instr::Readb(1),
                &Instr::Writeb(1),
                &Instr::Mload(2, 3),
                &Instr::Mstore(3, 2),
                &Instr::Halt,
            ]
        );
        assert_eq!(Instr::Readb(1).mnemonic(), "readb");
        assert_eq!(Instr::Writeb(1).mnemonic(), "writeb");
        assert_eq!(Instr::Mload(2, 3).mnemonic(), "mload");
        assert_eq!(Instr::Mstore(3, 2).mnemonic(), "mstore");
    }

    #[test]
    fn rejects_wrong_operand_count_for_io_and_memory_instructions() {
        for body in [
            "readb",
            "readb r1, r2",
            "writeb",
            "writeb r1, r2",
            "mload r1",
            "mload r1, r2, r3",
            "mstore r1",
            "mstore r1, r2, r3",
        ] {
            let error = parse_assembly(&format!(
                ".target cminus-reg-v1\nmain:\n    {body}\n    halt\n"
            ))
            .unwrap_err();
            assert!(
                error.message.contains("operand"),
                "'{body}' should report operand count, got '{}'",
                error.message
            );
        }
    }

    #[test]
    fn rejects_non_register_operands_for_io_and_memory_instructions() {
        for body in ["readb 5", "writeb x", "mload 1, r2", "mstore r1, r0"] {
            let error = parse_assembly(&format!(
                ".target cminus-reg-v1\nmain:\n    {body}\n    halt\n"
            ))
            .unwrap_err();
            assert!(
                error.message.contains("register"),
                "'{body}' should report a register error, got '{}'",
                error.message
            );
        }
    }
}
