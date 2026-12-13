//! 执行结果与源位置映射：最终变量、错误定位、轨迹与 JSON 输出。
//!
//! 结果 JSON 依据《寄存器目标指令集与虚拟机规格说明书》第 9 章：
//! ```json
//! {
//!   "target": "cminus-reg-v1",
//!   "status": "ok",
//!   "exit_code": 0,
//!   "steps": 25,
//!   "variables": [
//!     {"ir_name": "v1", "name": "a", "type": "int", "value": 7},
//!     {"ir_name": "v2", "name": "flag", "type": "bool", "value": true}
//!   ],
//!   "error": null
//! }
//! ```
//! 提供映射文件时变量使用源名称、源位置和源类型；没有映射文件时使用
//! 内部名称和目标指令位置，类型按 int 处理。

use crate::assembly::{LoadError, TARGET_ID};
use crate::machine::{ErrorCategory, ExecOutcome, Status, TraceEvent};
use serde::Deserialize;
use serde_json::{json, Map, Value};

pub use crate::assembly::DEFAULT_MAX_STEPS;

/// 编译器生成的源位置映射文件（program.map.json）。
#[derive(Debug, Clone, Default, Deserialize)]
pub struct MapFile {
    #[allow(dead_code)]
    pub target: Option<String>,
    /// 源文件路径（错误定位用）。
    pub source: Option<String>,
    /// 目标指令 → TAC 指令与源位置。
    #[serde(default)]
    pub instructions: Vec<MapInstruction>,
    /// TAC 临时变量 → 虚拟寄存器（保留供调试工具使用）。
    #[serde(default)]
    pub registers: Vec<MapRegister>,
    /// 变量元数据：内部名、源名称、类型、作用域、是否 main 最外层。
    #[serde(default)]
    pub variables: Vec<MapVariable>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct MapInstruction {
    pub asm_index: usize,
    pub tac_id: Option<u64>,
    pub line: Option<u32>,
    pub column: Option<u32>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct MapRegister {
    #[allow(dead_code)]
    pub temp: String,
    #[allow(dead_code)]
    pub register: String,
}

#[derive(Debug, Clone, Deserialize)]
pub struct MapVariable {
    pub ir_name: String,
    /// 源变量名；缺失时回退到内部名。
    #[serde(default)]
    pub name: Option<String>,
    /// "int" 或 "bool"；缺失时按 int 处理。
    #[serde(rename = "type", default)]
    pub type_name: Option<String>,
    #[serde(default)]
    pub scope_id: Option<i64>,
    #[serde(default)]
    pub main_outer: Option<bool>,
    #[serde(default)]
    pub line: Option<u32>,
    #[serde(default)]
    pub column: Option<u32>,
}

/// 从 JSON 文本解析映射文件；格式错误返回 None（按无映射处理并附警告）。
pub fn parse_map(source: &str) -> Option<MapFile> {
    serde_json::from_str(source).ok()
}

fn map_variable_type(variable: &MapVariable) -> &str {
    variable.type_name.as_deref().unwrap_or("int")
}

fn map_variable_name(variable: &MapVariable) -> &str {
    variable.name.as_deref().unwrap_or(&variable.ir_name)
}

/// 结果 JSON 中变量的输出顺序与过滤：
/// - 有映射：按映射文件中变量声明顺序输出；
/// - `--all-variables`：输出全部变量，否则只输出 `main` 最外层作用域变量。
fn ordered_result_variables(
    outcome: &ExecOutcome,
    map: Option<&MapFile>,
    all_variables: bool,
) -> Vec<(String, String, String, i32)> {
    // (ir_name, 显示名称, 类型, 值)
    let mut result = Vec::new();
    match map {
        Some(map) => {
            for variable in &map.variables {
                let main_outer = variable.main_outer.unwrap_or(false);
                if !all_variables && !main_outer {
                    continue;
                }
                let value = outcome
                    .variables
                    .iter()
                    .find(|(ir_name, _)| ir_name == &variable.ir_name)
                    .map(|(_, value)| *value);
                if let Some(value) = value {
                    result.push((
                        variable.ir_name.clone(),
                        map_variable_name(variable).to_string(),
                        map_variable_type(variable).to_string(),
                        value,
                    ));
                }
            }
            // 汇编中存在但映射缺失的变量（防御性处理，保持声明顺序）。
            for (ir_name, value) in &outcome.variables {
                if !map.variables.iter().any(|var| &var.ir_name == ir_name) {
                    result.push((ir_name.clone(), ir_name.clone(), "int".to_string(), *value));
                }
            }
        }
        None => {
            for (ir_name, value) in &outcome.variables {
                result.push((ir_name.clone(), ir_name.clone(), "int".to_string(), *value));
            }
        }
    }
    result
}

fn variable_json(ir_name: &str, name: &str, type_name: &str, value: i32) -> Value {
    let value_json = if type_name == "bool" {
        Value::Bool(value != 0)
    } else {
        Value::from(value)
    };
    json!({
        "ir_name": ir_name,
        "name": name,
        "type": type_name,
        "value": value_json,
    })
}

/// 由执行结果与可选映射构建结果 JSON（规格第 9 章的字段集合）。
pub fn build_result_json(
    outcome: &ExecOutcome,
    map: Option<&MapFile>,
    all_variables: bool,
) -> Value {
    let variables = ordered_result_variables(outcome, map, all_variables)
        .iter()
        .map(|(ir_name, name, type_name, value)| variable_json(ir_name, name, type_name, *value))
        .collect::<Vec<_>>();

    let error = outcome.error.as_ref().map(|error| {
        let mut location = Map::new();
        location.insert("asm_index".to_string(), Value::from(error.asm_index));
        location.insert("asm_line".to_string(), Value::from(error.asm_line));
        if let Some(map) = map {
            if let Some(instruction) = map
                .instructions
                .iter()
                .find(|entry| entry.asm_index == error.asm_index)
            {
                if let Some(line) = instruction.line {
                    location.insert("line".to_string(), Value::from(line));
                }
                if let Some(column) = instruction.column {
                    location.insert("column".to_string(), Value::from(column));
                }
            }
            if let Some(source) = &map.source {
                location.insert("file".to_string(), Value::from(source.clone()));
            }
        }
        json!({
            "category": error.category.as_str(),
            "kind": error.kind,
            "message": error.message,
            "location": Value::Object(location),
            "steps": error.steps,
        })
    });

    json!({
        "target": TARGET_ID,
        "status": outcome.status.as_str(),
        "exit_code": outcome.status.exit_code(),
        "steps": outcome.steps,
        "variables": variables,
        "error": error,
    })
}

/// 加载期错误的结果 JSON（不进入执行阶段，步数为 0）。
pub fn build_load_error_json(error: &LoadError) -> Value {
    let mut location = Map::new();
    location.insert("asm_line".to_string(), Value::from(error.line));
    json!({
        "target": TARGET_ID,
        "status": Status::TargetError.as_str(),
        "exit_code": Status::TargetError.exit_code(),
        "steps": 0,
        "variables": [],
        "error": {
            "category": ErrorCategory::Target.as_str(),
            "kind": "load-error",
            "message": error.message,
            "location": Value::Object(location),
            "steps": 0,
        },
    })
}

/// 将执行轨迹写为 JSONL（每行一条：步数、目标指令位置、操作码、被修改的寄存器或变量、修改后的值）。
pub fn trace_jsonl(trace: &[TraceEvent]) -> String {
    let mut output = String::new();
    for event in trace {
        let line = json!({
            "step": event.step,
            "asm_index": event.asm_index,
            "opcode": event.opcode,
            "register": event.written_register.map(|number| format!("r{number}")),
            "variable": event.written_variable,
            "memory": event.written_memory,
            "value": event.value,
        });
        output.push_str(&line.to_string());
        output.push('\n');
    }
    output
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::assembly::parse_assembly;
    use crate::machine::{execute, ExecOptions, Status};

    fn run(source: &str, map_json: Option<&str>, all_variables: bool) -> Value {
        let asm = parse_assembly(source).expect("load failed");
        let outcome = execute(
            &asm,
            ExecOptions {
                memory_words: 1024,
                ..ExecOptions::default()
            },
        );
        let map = map_json.and_then(parse_map);
        build_result_json(&outcome, map.as_ref(), all_variables)
    }

    const ASM: &str = ".target cminus-reg-v1\n.int v1\n.int v2\nmain:\n    movn 7, r1\n    store r1, [v1]\n    movn 0, r2\n    store r2, [v2]\n    halt\n";

    #[test]
    fn result_without_map_uses_internal_names() {
        let result = run(ASM, None, false);
        assert_eq!(result["target"], "cminus-reg-v1");
        assert_eq!(result["status"], "ok");
        assert_eq!(result["exit_code"], 0);
        assert_eq!(result["steps"], 5);
        assert_eq!(result["error"], Value::Null);
        let variables = result["variables"].as_array().expect("variables");
        assert_eq!(variables.len(), 2);
        assert_eq!(variables[0]["ir_name"], "v1");
        assert_eq!(variables[0]["name"], "v1");
        assert_eq!(variables[0]["type"], "int");
        assert_eq!(variables[0]["value"], 7);
        assert_eq!(variables[1]["value"], 0);
    }

    #[test]
    fn result_with_map_uses_source_names_and_bool_values() {
        let map = r#"{
            "target": "cminus-reg-v1",
            "source": "example.mc",
            "instructions": [],
            "registers": [],
            "variables": [
                {"ir_name": "v1", "name": "a", "type": "int", "scope_id": 1, "main_outer": true},
                {"ir_name": "v2", "name": "flag", "type": "bool", "scope_id": 1, "main_outer": true}
            ]
        }"#;
        let result = run(ASM, Some(map), false);
        let variables = result["variables"].as_array().expect("variables");
        assert_eq!(variables[0]["name"], "a");
        assert_eq!(variables[0]["value"], 7);
        assert_eq!(variables[1]["name"], "flag");
        assert_eq!(variables[1]["value"], false);
    }

    #[test]
    fn map_filters_non_main_outer_variables() {
        let map = r#"{
            "source": "example.mc",
            "variables": [
                {"ir_name": "v1", "name": "a", "type": "int", "main_outer": true},
                {"ir_name": "v2", "name": "inner", "type": "int", "main_outer": false}
            ]
        }"#;
        let filtered = run(ASM, Some(map), false);
        assert_eq!(filtered["variables"].as_array().unwrap().len(), 1);
        let all = run(ASM, Some(map), true);
        let variables = all["variables"].as_array().unwrap();
        assert_eq!(variables.len(), 2);
        assert_eq!(variables[1]["name"], "inner");
    }

    #[test]
    fn runtime_error_uses_source_location_from_map() {
        let asm = ".target cminus-reg-v1\n.int v1\nmain:\n    movn 1, r1\n    movn 0, r2\n    div r1, r2, r3\n    halt\n";
        let map = r#"{
            "source": "demo.mc",
            "instructions": [
                {"asm_index": 1, "tac_id": 1, "line": 3, "column": 9},
                {"asm_index": 2, "tac_id": 2, "line": 3, "column": 13},
                {"asm_index": 3, "tac_id": 3, "line": 3, "column": 17}
            ],
            "variables": [{"ir_name": "v1", "name": "a", "type": "int", "main_outer": true}]
        }"#;
        let result = run(asm, Some(map), false);
        assert_eq!(result["status"], "runtime-error");
        assert_eq!(result["exit_code"], 1);
        let error = &result["error"];
        assert_eq!(error["category"], "runtime");
        assert_eq!(error["kind"], "divide-by-zero");
        assert_eq!(error["location"]["file"], "demo.mc");
        assert_eq!(error["location"]["line"], 3);
        assert_eq!(error["location"]["column"], 17);
        assert_eq!(error["steps"], 3);
    }

    #[test]
    fn load_error_json_shape() {
        let error = LoadError {
            line: 4,
            message: "undefined jump target 'L9'".to_string(),
        };
        let result = build_load_error_json(&error);
        assert_eq!(result["status"], "target-error");
        assert_eq!(result["exit_code"], 2);
        assert_eq!(result["error"]["location"]["asm_line"], 4);
        assert_eq!(result["variables"].as_array().unwrap().len(), 0);
    }

    #[test]
    fn trace_jsonl_records_modified_state() {
        let asm = parse_assembly(ASM).expect("load failed");
        let outcome = execute(
            &asm,
            ExecOptions {
                collect_trace: true,
                ..ExecOptions::default()
            },
        );
        assert_eq!(outcome.trace.len(), 5);
        let first = &outcome.trace[0];
        assert_eq!(first.step, 1);
        assert_eq!(first.opcode, "movn");
        assert_eq!(first.written_register, Some(1));
        assert_eq!(first.value, Some(7));
        let text = trace_jsonl(&outcome.trace);
        let lines: Vec<&str> = text.lines().collect();
        assert_eq!(lines.len(), 5);
        let parsed: Value = serde_json::from_str(lines[1]).expect("valid jsonl");
        assert_eq!(parsed["opcode"], "store");
        assert_eq!(parsed["variable"], "v1");
        assert_eq!(parsed["value"], 7);
    }

    #[test]
    fn invalid_map_json_is_treated_as_missing() {
        assert!(parse_map("{ not json").is_none());
    }

    #[test]
    fn memory_error_uses_source_location_from_map() {
        let asm =
            ".target cminus-reg-v1\n.int v1\nmain:\n    movn -1, r1\n    mload r1, r2\n    halt\n";
        let map = r#"{
            "source": "mem.mc",
            "instructions": [
                {"asm_index": 1, "tac_id": 1, "line": 2, "column": 5},
                {"asm_index": 2, "tac_id": 2, "line": 3, "column": 9}
            ],
            "variables": [{"ir_name": "v1", "name": "a", "type": "int", "main_outer": true}]
        }"#;
        let result = run(asm, Some(map), false);
        assert_eq!(result["status"], "runtime-error");
        assert_eq!(result["exit_code"], 1);
        let error = &result["error"];
        assert_eq!(error["category"], "runtime");
        assert_eq!(error["kind"], "negative-address");
        assert_eq!(error["location"]["file"], "mem.mc");
        assert_eq!(error["location"]["line"], 3);
        assert_eq!(error["location"]["column"], 9);
        assert_eq!(error["steps"], 2);
    }

    #[test]
    fn trace_jsonl_records_memory_writes() {
        let asm = parse_assembly(
            ".target cminus-reg-v1\nmain:\n    movn 3, r1\n    mstore r1, r1\n    halt\n",
        )
        .expect("load failed");
        let outcome = execute(
            &asm,
            ExecOptions {
                collect_trace: true,
                ..ExecOptions::default()
            },
        );
        assert_eq!(outcome.status, Status::Ok);
        let text = trace_jsonl(&outcome.trace);
        let lines: Vec<&str> = text.lines().collect();
        assert_eq!(lines.len(), 3);
        let parsed: Value = serde_json::from_str(lines[1]).expect("valid jsonl");
        assert_eq!(parsed["opcode"], "mstore");
        assert_eq!(parsed["memory"], 3);
        assert_eq!(parsed["register"], Value::Null);
        assert_eq!(parsed["value"], 3);
    }
}
