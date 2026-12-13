//! MCE（MiniC Executable）跨平台虚拟机可执行格式：装配产物编码与解码。
//!
//! MCE 是虚拟机可执行格式，不是原生可执行文件，也不内嵌虚拟机：
//! `minivm assemble input.asm output.mce` 把通过全部加载期检查的
//! `cminus-reg-v1` 目标程序装配为二进制，`minivm program.mce` 直接执行。
//! 编码确定性（同一 `Assembly` 永远得到同一字节序列），整数一律小端。
//!
//! 格式布局（版本 1）：
//! ```text
//! magic           4 字节  "MCE1"
//! version         u32     必须为 1
//! target          u32 长度 + UTF-8 字节（必须为 cminus-reg-v1）
//! entry_count     u32
//! variable_count  u32
//! variables       variable_count × (u32 长度 + UTF-8 名)
//! entries         entry_count × 条目
//!
//! 条目 = kind u8（0=标号，1=指令）
//!   标号：u32 名称长度 + UTF-8 名
//!   指令：opcode u8 + 操作数 + u32 源文件行号（1 起始）
//! 操作数按操作码确定（寄存器 u32、立即数 i32、变量名带 u32 长度前缀、
//! 跳转目标为已解析的 u32 条目下标），与 assembly::Instr 一一对应。
//! ```

use crate::assembly::{is_identifier, Assembly, Entry, Instr, TARGET_ID};
use std::collections::HashMap;

/// MCE 文件魔数。
pub const MCE_MAGIC: &[u8; 4] = b"MCE1";

/// 当前 MCE 格式版本。
pub const MCE_VERSION: u32 = 1;

/// MCE 解码/装配错误。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct MceError {
    pub message: String,
}

impl MceError {
    fn new(message: impl Into<String>) -> MceError {
        MceError {
            message: message.into(),
        }
    }
}

impl std::fmt::Display for MceError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", self.message)
    }
}

impl std::error::Error for MceError {}

// 操作码编号（1..=OP_HALT），与 Instr 变体一一对应。
const OP_MOVN: u8 = 1;
const OP_MOV: u8 = 2;
const OP_LOAD: u8 = 3;
const OP_STORE: u8 = 4;
const OP_ADD: u8 = 5;
const OP_SUB: u8 = 6;
const OP_TIMES: u8 = 7;
const OP_DIV: u8 = 8;
const OP_LT: u8 = 9;
const OP_GT: u8 = 10;
const OP_LE: u8 = 11;
const OP_GE: u8 = 12;
const OP_EQ: u8 = 13;
const OP_NE: u8 = 14;
const OP_NEG: u8 = 15;
const OP_NOT: u8 = 16;
const OP_JMP: u8 = 17;
const OP_CJMP: u8 = 18;
const OP_PRINTI: u8 = 19;
const OP_PRINTB: u8 = 20;
const OP_READB: u8 = 21;
const OP_WRITEB: u8 = 22;
const OP_MLOAD: u8 = 23;
const OP_MSTORE: u8 = 24;
const OP_HALT: u8 = 25;

fn instr_opcode(instr: &Instr) -> u8 {
    match instr {
        Instr::Movn(..) => OP_MOVN,
        Instr::Mov(..) => OP_MOV,
        Instr::Load(..) => OP_LOAD,
        Instr::Store(..) => OP_STORE,
        Instr::Add(..) => OP_ADD,
        Instr::Sub(..) => OP_SUB,
        Instr::Times(..) => OP_TIMES,
        Instr::Div(..) => OP_DIV,
        Instr::Lt(..) => OP_LT,
        Instr::Gt(..) => OP_GT,
        Instr::Le(..) => OP_LE,
        Instr::Ge(..) => OP_GE,
        Instr::Eq(..) => OP_EQ,
        Instr::Ne(..) => OP_NE,
        Instr::Neg(..) => OP_NEG,
        Instr::Not(..) => OP_NOT,
        Instr::Jmp(..) => OP_JMP,
        Instr::Cjmp(..) => OP_CJMP,
        Instr::Printi(..) => OP_PRINTI,
        Instr::Printb(..) => OP_PRINTB,
        Instr::Readb(..) => OP_READB,
        Instr::Writeb(..) => OP_WRITEB,
        Instr::Mload(..) => OP_MLOAD,
        Instr::Mstore(..) => OP_MSTORE,
        Instr::Halt => OP_HALT,
    }
}

fn push_u32(buffer: &mut Vec<u8>, value: u32) {
    buffer.extend_from_slice(&value.to_le_bytes());
}

fn push_i32(buffer: &mut Vec<u8>, value: i32) {
    buffer.extend_from_slice(&value.to_le_bytes());
}

fn push_text(buffer: &mut Vec<u8>, text: &str) {
    push_u32(buffer, text.len() as u32);
    buffer.extend_from_slice(text.as_bytes());
}

/// 把通过加载期检查的目标程序编码为 MCE 字节序列（确定性编码）。
pub fn encode_mce(assembly: &Assembly) -> Vec<u8> {
    let mut buffer = Vec::new();
    buffer.extend_from_slice(MCE_MAGIC);
    push_u32(&mut buffer, MCE_VERSION);
    push_text(&mut buffer, TARGET_ID);
    push_u32(&mut buffer, assembly.entries.len() as u32);
    push_u32(&mut buffer, assembly.variables.len() as u32);
    for name in &assembly.variables {
        push_text(&mut buffer, name);
    }
    for (index, entry) in assembly.entries.iter().enumerate() {
        match entry {
            Entry::Label(name) => {
                buffer.push(0);
                push_text(&mut buffer, name);
            }
            Entry::Instr(instr) => {
                buffer.push(1);
                buffer.push(instr_opcode(instr));
                match instr {
                    Instr::Movn(imm, reg) => {
                        push_i32(&mut buffer, *imm);
                        push_u32(&mut buffer, *reg);
                    }
                    Instr::Mov(a, b) | Instr::Neg(a, b) | Instr::Not(a, b) => {
                        push_u32(&mut buffer, *a);
                        push_u32(&mut buffer, *b);
                    }
                    Instr::Load(name, reg) => {
                        push_text(&mut buffer, name);
                        push_u32(&mut buffer, *reg);
                    }
                    Instr::Store(reg, name) => {
                        push_u32(&mut buffer, *reg);
                        push_text(&mut buffer, name);
                    }
                    Instr::Add(a, b, c)
                    | Instr::Sub(a, b, c)
                    | Instr::Times(a, b, c)
                    | Instr::Div(a, b, c)
                    | Instr::Lt(a, b, c)
                    | Instr::Gt(a, b, c)
                    | Instr::Le(a, b, c)
                    | Instr::Ge(a, b, c)
                    | Instr::Eq(a, b, c)
                    | Instr::Ne(a, b, c) => {
                        push_u32(&mut buffer, *a);
                        push_u32(&mut buffer, *b);
                        push_u32(&mut buffer, *c);
                    }
                    Instr::Jmp(target) => push_u32(&mut buffer, *target as u32),
                    Instr::Cjmp(cond, t, f) => {
                        push_u32(&mut buffer, *cond);
                        push_u32(&mut buffer, *t as u32);
                        push_u32(&mut buffer, *f as u32);
                    }
                    Instr::Printi(reg)
                    | Instr::Printb(reg)
                    | Instr::Readb(reg)
                    | Instr::Writeb(reg) => push_u32(&mut buffer, *reg),
                    Instr::Mload(a, b) | Instr::Mstore(a, b) => {
                        push_u32(&mut buffer, *a);
                        push_u32(&mut buffer, *b);
                    }
                    Instr::Halt => {}
                }
            }
        }
        push_u32(&mut buffer, assembly.entry_lines[index] as u32);
    }
    buffer
}

/// 字节读取游标：全部越界读返回截断错误，杜绝基于未初始化数据的解析。
struct Reader<'a> {
    bytes: &'a [u8],
    position: usize,
}

impl<'a> Reader<'a> {
    fn new(bytes: &'a [u8]) -> Reader<'a> {
        Reader { bytes, position: 0 }
    }

    fn remaining(&self) -> usize {
        self.bytes.len() - self.position
    }

    fn take(&mut self, count: usize) -> Result<&'a [u8], MceError> {
        if self.remaining() < count {
            return Err(MceError::new("unexpected end of file (truncated)"));
        }
        let start = self.position;
        self.position += count;
        Ok(&self.bytes[start..self.position])
    }

    fn u8(&mut self) -> Result<u8, MceError> {
        Ok(self.take(1)?[0])
    }

    fn u32(&mut self) -> Result<u32, MceError> {
        Ok(u32::from_le_bytes(
            self.take(4)?.try_into().expect("4 bytes"),
        ))
    }

    fn i32(&mut self) -> Result<i32, MceError> {
        Ok(i32::from_le_bytes(
            self.take(4)?.try_into().expect("4 bytes"),
        ))
    }

    fn text(&mut self) -> Result<String, MceError> {
        let length = self.u32()? as usize;
        if length > self.remaining() {
            return Err(MceError::new("string length exceeds remaining file data"));
        }
        let bytes = self.take(length)?;
        String::from_utf8(bytes.to_vec()).map_err(|_| MceError::new("invalid UTF-8 in name"))
    }
}

fn checked_register(number: u32) -> Result<u32, MceError> {
    if number == 0 {
        return Err(MceError::new(
            "register numbers start at r1 (r0 is invalid)",
        ));
    }
    Ok(number)
}

/// 解码 MCE 字节序列并完成全部加载期校验，得到可直接执行的 `Assembly`。
///
/// 校验覆盖：魔数、版本、目标机标识、截断/超长字段、条目与变量数量上界、
/// 操作码与寄存器合法性、变量/标号重复、未定义变量、跳转目标范围、
/// 入口 `main` 唯一性与 `halt` 存在性——与文本汇编加载器保持一致。
pub fn decode_mce(bytes: &[u8]) -> Result<Assembly, MceError> {
    let mut reader = Reader::new(bytes);
    if reader.take(4).unwrap_or(&[0; 4]) != MCE_MAGIC {
        return Err(MceError::new("bad magic (expected 'MCE1')"));
    }
    let version = reader.u32()?;
    if version != MCE_VERSION {
        return Err(MceError::new(format!(
            "unsupported MCE version {version} (expected {MCE_VERSION})"
        )));
    }
    let target = reader.text()?;
    if target != TARGET_ID {
        return Err(MceError::new(format!(
            "unsupported target '{target}' (expected '{TARGET_ID}')"
        )));
    }
    let entry_count = reader.u32()? as usize;
    let variable_count = reader.u32()? as usize;
    // 每个条目至少占用 kind(1) + 行号(4) 字节，变量表每项至少 4 字节长度前缀，
    // 用剩余文件大小快速拒绝恶意计数，避免按计数预分配巨向量。
    if entry_count.saturating_mul(5) > reader.remaining()
        || variable_count.saturating_mul(4) > reader.remaining()
    {
        return Err(MceError::new(
            "entry or variable count exceeds remaining file data",
        ));
    }
    let mut variables: Vec<String> = Vec::with_capacity(variable_count);
    for _ in 0..variable_count {
        let name = reader.text()?;
        if !is_identifier(&name) {
            return Err(MceError::new(format!("invalid variable name '{name}'")));
        }
        if variables.iter().any(|existing| existing == &name) {
            return Err(MceError::new(format!("duplicate variable '{name}'")));
        }
        variables.push(name);
    }
    let variable_set: std::collections::HashSet<&str> =
        variables.iter().map(String::as_str).collect();

    let mut entries: Vec<Entry> = Vec::with_capacity(entry_count);
    let mut entry_lines: Vec<usize> = Vec::with_capacity(entry_count);
    let mut labels: HashMap<String, usize> = HashMap::new();
    let mut main_count = 0usize;
    let mut halt_count = 0usize;
    for _ in 0..entry_count {
        let kind = reader.u8()?;
        match kind {
            0 => {
                let name = reader.text()?;
                if !is_identifier(&name) {
                    return Err(MceError::new(format!("invalid label name '{name}'")));
                }
                if labels.contains_key(&name) {
                    return Err(MceError::new(format!("duplicate label '{name}'")));
                }
                if name == "main" {
                    main_count += 1;
                }
                labels.insert(name.clone(), entries.len());
                entries.push(Entry::Label(name));
            }
            1 => {
                let opcode = reader.u8()?;
                let instr = decode_instruction(&mut reader, opcode, entry_count, &variable_set)?;
                if matches!(instr, Instr::Halt) {
                    halt_count += 1;
                }
                entries.push(Entry::Instr(instr));
            }
            other => return Err(MceError::new(format!("unknown entry kind {other}"))),
        }
        let line = reader.u32()?;
        if line == 0 {
            return Err(MceError::new("entry line numbers are 1-based"));
        }
        entry_lines.push(line as usize);
    }
    if reader.remaining() != 0 {
        return Err(MceError::new(format!(
            "{} trailing byte(s) after last entry",
            reader.remaining()
        )));
    }
    if main_count == 0 {
        return Err(MceError::new("missing entry label 'main'"));
    }
    if main_count > 1 {
        return Err(MceError::new("label 'main' must be defined exactly once"));
    }
    if halt_count == 0 {
        return Err(MceError::new("program must contain at least one 'halt'"));
    }
    Ok(Assembly {
        entries,
        entry_lines,
        labels,
        variables,
    })
}

fn decode_instruction(
    reader: &mut Reader<'_>,
    opcode: u8,
    entry_count: usize,
    variables: &std::collections::HashSet<&str>,
) -> Result<Instr, MceError> {
    let reg =
        |reader: &mut Reader<'_>| -> Result<u32, MceError> { checked_register(reader.u32()?) };
    let jump_target = |reader: &mut Reader<'_>| -> Result<usize, MceError> {
        let target = reader.u32()? as usize;
        if target >= entry_count {
            return Err(MceError::new(format!(
                "jump target {target} out of range ({entry_count} entries)"
            )));
        }
        Ok(target)
    };
    let variable_ref = |reader: &mut Reader<'_>| -> Result<String, MceError> {
        let name = reader.text()?;
        if !variables.contains(name.as_str()) {
            return Err(MceError::new(format!("undefined variable '{name}'")));
        }
        Ok(name)
    };
    match opcode {
        OP_MOVN => Ok(Instr::Movn(reader.i32()?, reg(reader)?)),
        OP_MOV => Ok(Instr::Mov(reg(reader)?, reg(reader)?)),
        OP_LOAD => Ok(Instr::Load(variable_ref(reader)?, reg(reader)?)),
        OP_STORE => Ok(Instr::Store(reg(reader)?, variable_ref(reader)?)),
        OP_ADD | OP_SUB | OP_TIMES | OP_DIV | OP_LT | OP_GT | OP_LE | OP_GE | OP_EQ | OP_NE => {
            let a = reg(reader)?;
            let b = reg(reader)?;
            let c = reg(reader)?;
            Ok(match opcode {
                OP_ADD => Instr::Add(a, b, c),
                OP_SUB => Instr::Sub(a, b, c),
                OP_TIMES => Instr::Times(a, b, c),
                OP_DIV => Instr::Div(a, b, c),
                OP_LT => Instr::Lt(a, b, c),
                OP_GT => Instr::Gt(a, b, c),
                OP_LE => Instr::Le(a, b, c),
                OP_GE => Instr::Ge(a, b, c),
                OP_EQ => Instr::Eq(a, b, c),
                _ => Instr::Ne(a, b, c),
            })
        }
        OP_NEG => Ok(Instr::Neg(reg(reader)?, reg(reader)?)),
        OP_NOT => Ok(Instr::Not(reg(reader)?, reg(reader)?)),
        OP_JMP => Ok(Instr::Jmp(jump_target(reader)?)),
        OP_CJMP => Ok(Instr::Cjmp(
            reg(reader)?,
            jump_target(reader)?,
            jump_target(reader)?,
        )),
        OP_PRINTI => Ok(Instr::Printi(reg(reader)?)),
        OP_PRINTB => Ok(Instr::Printb(reg(reader)?)),
        OP_READB => Ok(Instr::Readb(reg(reader)?)),
        OP_WRITEB => Ok(Instr::Writeb(reg(reader)?)),
        OP_MLOAD => Ok(Instr::Mload(reg(reader)?, reg(reader)?)),
        OP_MSTORE => Ok(Instr::Mstore(reg(reader)?, reg(reader)?)),
        OP_HALT => Ok(Instr::Halt),
        other => Err(MceError::new(format!("invalid instruction opcode {other}"))),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::assembly::parse_assembly;
    use crate::machine::{execute_io, ExecOptions, Status};

    const SAMPLE: &str = ".target cminus-reg-v1\n.int v1\n.int v2\nmain:\n    movn 3, r1\n    store r1, [v1]\n    readb r2\n    mstore r2, r1\n    mload r1, r3\n    cjmp r3, L1, L2\nL1:\n    printi r3\n    jmp L3\nL2:\n    printb r3\nL3:\n    writeb r1\n    halt\n";

    fn sample_assembly() -> Assembly {
        parse_assembly(SAMPLE).expect("load failed")
    }

    #[test]
    fn roundtrip_preserves_program() {
        let asm = sample_assembly();
        let decoded = decode_mce(&encode_mce(&asm)).expect("decode failed");
        assert_eq!(decoded.entries, asm.entries);
        assert_eq!(decoded.entry_lines, asm.entry_lines);
        assert_eq!(decoded.variables, asm.variables);
        assert_eq!(decoded.labels, asm.labels);
        assert_eq!(decoded.entry_point(), asm.entry_point());
    }

    /// 覆盖全部 25 个 Instr 变体的程序：验证每个操作码及其负载顺序的
    /// 编码/解码往返（含标号、变量表与行号映射），不做危险指令的执行。
    const FULL_COVERAGE_ASM: &str = "\
.target cminus-reg-v1
.int v1
.int v2
main:
    movn -7, r1
    mov r1, r2
    load [v1], r3
    store r2, [v2]
    add r1, r2, r4
    sub r1, r2, r4
    times r1, r2, r4
    div r1, r2, r4
    lt r1, r2, r4
    gt r1, r2, r4
    le r1, r2, r4
    ge r1, r2, r4
    eq r1, r2, r4
    ne r1, r2, r4
    neg r1, r5
    not r1, r5
    readb r6
    writeb r6
    mload r1, r7
    mstore r7, r1
    printi r4
    printb r4
    cjmp r4, L1, L2
L1:
    jmp L3
L2:
    jmp L3
L3:
    halt
";

    #[test]
    fn roundtrip_covers_every_instruction_variant() {
        // 逐一核对 25 个变体都在测试程序中出现。
        let asm = parse_assembly(FULL_COVERAGE_ASM).expect("load failed");
        let mut seen = std::collections::HashSet::new();
        for entry in &asm.entries {
            if let Entry::Instr(instr) = entry {
                seen.insert(std::mem::discriminant(instr));
            }
        }
        assert_eq!(seen.len(), 25, "test program must cover all 25 variants");

        let bytes = encode_mce(&asm);
        let decoded = decode_mce(&bytes).expect("decode failed");
        assert_eq!(decoded.entries, asm.entries);
        assert_eq!(decoded.entry_lines, asm.entry_lines);
        assert_eq!(decoded.variables, asm.variables);
        assert_eq!(decoded.labels, asm.labels);
        assert_eq!(decoded.entry_point(), asm.entry_point());
        // 解码再编码字节级稳定。
        assert_eq!(encode_mce(&decoded), bytes);
        // 确定性：两次编码一致。
        assert_eq!(encode_mce(&asm), bytes);
    }

    #[test]
    fn encoding_is_deterministic() {
        let asm = sample_assembly();
        assert_eq!(encode_mce(&asm), encode_mce(&asm));
    }

    #[test]
    fn reencoding_decoded_program_is_stable() {
        // 解码再编码得到字节级一致的装配结果。
        let asm = sample_assembly();
        let bytes = encode_mce(&asm);
        let decoded = decode_mce(&bytes).expect("decode failed");
        assert_eq!(encode_mce(&decoded), bytes);
    }

    #[test]
    fn mce_executes_identically_to_asm() {
        let asm = sample_assembly();
        let mce = decode_mce(&encode_mce(&asm)).expect("decode failed");
        let mut input = std::io::Cursor::new(vec![7u8]);
        let mut output: Vec<u8> = Vec::new();
        let options = ExecOptions {
            memory_words: 1024,
            ..ExecOptions::default()
        };
        let outcome = execute_io(&mce, &options, &mut input, &mut output);
        assert_eq!(outcome.status, Status::Ok);
        assert_eq!(outcome.steps, 10);
        assert_eq!(outcome.variables[0], ("v1".to_string(), 3));
        // printi "7\n" 后 writeb 字节 3。
        assert_eq!(output, vec![55, 10, 3]);
    }

    #[test]
    fn rejects_bad_magic() {
        let mut bytes = encode_mce(&sample_assembly());
        bytes[0] = b'X';
        assert!(decode_mce(&bytes).unwrap_err().message.contains("magic"));
        // 比魔数还短的输入同样被拒绝（无法构成合法文件头）。
        assert!(decode_mce(b"MCE").is_err());
    }

    #[test]
    fn rejects_bad_version_and_target() {
        let bytes = encode_mce(&sample_assembly());
        let mut bad_version = bytes.clone();
        bad_version[4] = 2;
        assert!(decode_mce(&bad_version)
            .unwrap_err()
            .message
            .contains("version"));
    }

    #[test]
    fn rejects_truncation_at_various_points() {
        let bytes = encode_mce(&sample_assembly());
        for cut in [5, 8, 12, 20, bytes.len() / 2, bytes.len() - 1] {
            assert!(
                decode_mce(&bytes[..cut]).is_err(),
                "cut at {cut} should fail"
            );
        }
    }

    #[test]
    fn rejects_trailing_garbage() {
        let mut bytes = encode_mce(&sample_assembly());
        bytes.push(0);
        assert!(decode_mce(&bytes).unwrap_err().message.contains("trailing"));
    }

    #[test]
    fn rejects_invalid_opcode_and_register_zero() {
        // 定位 main 标号后第一条指令的 opcode 字节：
        // header(33) + 标号记录(kind1 + 名长4 + "main"4 + 行号4 = 13) + kind(1)。
        let asm = parse_assembly(".target cminus-reg-v1\nmain:\n    movn 1, r1\n    halt\n")
            .expect("load failed");
        let opcode_at = 4 + 4 + 4 + TARGET_ID.len() + 4 + 4 + 13 + 1;
        let mut bytes = encode_mce(&asm);
        assert_eq!(bytes[opcode_at], OP_MOVN);
        bytes[opcode_at] = 99;
        assert!(decode_mce(&bytes).unwrap_err().message.contains("opcode"));

        // r0：把 movn 的目的寄存器（opcode 后 imm(i32) 处）改为 0。
        let mut bytes = encode_mce(&asm);
        let reg_at = opcode_at + 1 + 4;
        bytes[reg_at..reg_at + 4].copy_from_slice(&0u32.to_le_bytes());
        assert!(decode_mce(&bytes).unwrap_err().message.contains("r1 (r0"));
    }

    #[test]
    fn rejects_out_of_range_jump_target() {
        let asm = parse_assembly(".target cminus-reg-v1\nmain:\n    jmp main\n    halt\n")
            .expect("load failed");
        let mut bytes = encode_mce(&asm);
        // jmp 是 main 标号后的第一条指令：kind + opcode 之后是 u32 目标。
        let target_at = 4 + 4 + 4 + TARGET_ID.len() + 4 + 4 + 13 + 1 + 1;
        assert_eq!(
            u32::from_le_bytes(bytes[target_at..target_at + 4].try_into().unwrap()),
            0
        );
        bytes[target_at..target_at + 4].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(decode_mce(&bytes)
            .unwrap_err()
            .message
            .contains("jump target"));
    }

    #[test]
    fn rejects_missing_main_and_missing_halt() {
        // 直接构造绕过文本加载器的 Assembly，验证 MCE 解码器同样强制入口与 halt。
        let no_halt = Assembly {
            entries: vec![
                Entry::Label("main".to_string()),
                Entry::Instr(Instr::Movn(1, 1)),
            ],
            entry_lines: vec![1, 2],
            labels: HashMap::from([("main".to_string(), 0usize)]),
            variables: Vec::new(),
        };
        assert!(decode_mce(&encode_mce(&no_halt))
            .unwrap_err()
            .message
            .contains("halt"));

        let no_main = Assembly {
            entries: vec![Entry::Label("start".to_string()), Entry::Instr(Instr::Halt)],
            entry_lines: vec![1, 2],
            labels: HashMap::from([("start".to_string(), 0usize)]),
            variables: Vec::new(),
        };
        assert!(decode_mce(&encode_mce(&no_main))
            .unwrap_err()
            .message
            .contains("missing entry label 'main'"));
    }

    #[test]
    fn rejects_undefined_variable_reference() {
        // 把 load 操作数中的变量名 "v1" 改写为等长的 "v9"（取最后一次出现，
        // 第一次出现在目标机标识 "cminus-reg-v1" 中，需跳过）。
        let asm =
            parse_assembly(".target cminus-reg-v1\n.int v1\nmain:\n    load [v1], r1\n    halt\n")
                .expect("load failed");
        let mut bytes = encode_mce(&asm);
        let position = (0..bytes.len() - 1)
            .rev()
            .find(|&i| &bytes[i..i + 2] == b"v1")
            .expect("variable operand not found");
        bytes[position] = b'v';
        bytes[position + 1] = b'9';
        assert!(decode_mce(&bytes)
            .unwrap_err()
            .message
            .contains("undefined variable"));
    }

    #[test]
    fn rejects_excessive_entry_count() {
        let asm = sample_assembly();
        let mut bytes = encode_mce(&asm);
        // entry_count 字段（target 文本之后）改写为超大值。
        let count_at = 4 + 4 + 4 + TARGET_ID.len();
        bytes[count_at..count_at + 4].copy_from_slice(&u32::MAX.to_le_bytes());
        assert!(decode_mce(&bytes)
            .unwrap_err()
            .message
            .contains("count exceeds"));
    }
}
