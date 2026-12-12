//! minic 统一驱动：调用 C 编译器 minicc 与 Rust 虚拟机 minivm，
//! 汇总生成 `report.html` 流程展示页（架构文档 6.2、9.3）。
//!
//! ```text
//! minic run input.mc --out-dir results/example [--no-opt] [--minicc PATH] [--minivm PATH]
//! ```
//!
//! 退出状态：成功为 0；失败时保留底层模块的退出状态，并指出失败模块。

use std::path::{Path, PathBuf};
use std::process::{Command, ExitCode};

const USAGE: &str = "\
minic — MiniC unified driver (minicc + minivm + report)

USAGE:
    minic run <input.mc> --out-dir <DIR> [OPTIONS]

OPTIONS:
    --no-opt          compile from unoptimized TAC
    --minicc <PATH>   path to the minicc executable
    --minivm <PATH>   path to the minivm executable
    -h, --help        print this help

EXIT STATUS:
    0   success
    *   the failing module's exit status is preserved (minicc/minivm)
";

fn print_usage() {
    print!("{USAGE}");
}

fn escape_html(text: &str) -> String {
    text.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
        .replace('"', "&quot;")
}

fn read_text(path: &Path) -> Option<String> {
    std::fs::read_to_string(path).ok()
}

/// 在显式参数、环境变量、可执行文件同目录与 PATH 中查找工具。
fn locate_tool(explicit: Option<&str>, env_name: &str, tool: &str) -> String {
    if let Some(path) = explicit {
        return path.to_string();
    }
    if let Ok(path) = std::env::var(env_name) {
        return path;
    }
    if let Ok(exe) = std::env::current_exe() {
        let sibling = exe
            .parent()
            .map(|dir| dir.join(format!("{tool}.exe")))
            .unwrap_or_default();
        if sibling.is_file() {
            return sibling.to_string_lossy().into_owned();
        }
        let sibling = exe.parent().map(|dir| dir.join(tool)).unwrap_or_default();
        if sibling.is_file() {
            return sibling.to_string_lossy().into_owned();
        }
    }
    tool.to_string()
}

fn run_command(program: &str, args: &[String], module: &str) -> Result<(), (String, ExitCode)> {
    let status = Command::new(program).args(args).status().map_err(|error| {
        (
            format!("cannot start {module} '{program}': {error}"),
            ExitCode::from(2),
        )
    })?;
    if status.success() {
        Ok(())
    } else {
        let code = status.code().unwrap_or(2);
        Err((
            format!("{module} failed with exit status {code}"),
            ExitCode::from(code as u8),
        ))
    }
}

/// 在结果目录中定位目标汇编：优先 <源文件主干>.asm，否则取第一个 .asm。
fn find_assembly(out_dir: &Path, input: &Path) -> Option<PathBuf> {
    let stem = input.file_stem()?.to_string_lossy().into_owned();
    let preferred = out_dir.join(format!("{stem}.asm"));
    if preferred.is_file() {
        return Some(preferred);
    }
    let entries = std::fs::read_dir(out_dir).ok()?;
    for entry in entries.flatten() {
        let path = entry.path();
        if path.extension().is_some_and(|ext| ext == "asm") {
            return Some(path);
        }
    }
    None
}

/// 生成汇总展示页：嵌入源程序、各阶段文件与执行结果。
fn generate_report(out_dir: &Path, input: &Path, asm_path: &Path, result_path: &Path) {
    let mut html = String::new();
    html.push_str("<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n<meta charset=\"UTF-8\">\n");
    html.push_str("<title>MiniC 编译流程报告</title>\n");
    html.push_str(
        "<style>\
         body{font-family:sans-serif;margin:2em auto;max-width:960px;line-height:1.5}\
         h1,h2{border-bottom:1px solid #ccc;padding-bottom:.2em}\
         pre{background:#f6f8fa;border:1px solid #ddd;border-radius:6px;\
         padding:1em;overflow:auto;white-space:pre-wrap}\
         table{border-collapse:collapse}td,th{border:1px solid #ccc;padding:.3em .6em}\
         .ok{color:#1a7f37}.err{color:#cf222e}\
         </style>\n</head>\n<body>\n",
    );
    html.push_str("<h1>MiniC 编译流程报告</h1>\n");
    html.push_str(&format!(
        "<p>源文件：<code>{}</code></p>\n",
        escape_html(&input.display().to_string())
    ));

    if let Some(result_text) = read_text(result_path) {
        let heading = if result_text.contains("\"status\": \"ok\"")
            || result_text.contains("\"status\":\"ok\"")
        {
            "<h2>执行结果</h2>\n<p class=\"ok\">执行成功</p>\n"
        } else {
            "<h2>执行结果</h2>\n<p class=\"err\">执行失败（见错误信息）</p>\n"
        };
        html.push_str(heading);
        html.push_str(&format!("<pre>{}</pre>\n", escape_html(&result_text)));
    }

    if let Some(source_text) = read_text(input) {
        html.push_str("<h2>源程序</h2>\n");
        html.push_str(&format!("<pre>{}</pre>\n", escape_html(&source_text)));
    }

    let mut sections: Vec<(&str, PathBuf)> = vec![
        ("Token 流", out_dir.join("tokens.json")),
        ("AST", out_dir.join("ast.json")),
        ("符号表", out_dir.join("symbols.json")),
        ("语义检查后的 AST", out_dir.join("checked_ast.json")),
        ("原始 TAC", out_dir.join("program.tac")),
        ("优化后 TAC", out_dir.join("program.opt.tac")),
        ("优化统计", out_dir.join("program.opt.json")),
    ];
    sections.push(("目标代码", asm_path.to_path_buf()));
    for (title, path) in sections {
        if let Some(text) = read_text(&path) {
            html.push_str(&format!("<h2>{}</h2>\n", title));
            html.push_str(&format!("<pre>{}</pre>\n", escape_html(&text)));
        }
    }

    for (title, image) in [
        ("AST 图", "ast.svg"),
        ("原始 CFG", "program.cfg.svg"),
        ("优化后 CFG", "program.opt.cfg.svg"),
    ] {
        if out_dir.join(image).is_file() {
            html.push_str(&format!("<h2>{}</h2>\n", title));
            html.push_str(&format!("<img src=\"{}\" alt=\"{}\" style=\"max-width:100%;overflow:auto;border:1px solid #ddd\">\n", image, title));
        }
    }

    html.push_str("</body>\n</html>\n");
    let report_path = out_dir.join("report.html");
    match std::fs::write(&report_path, html) {
        Ok(()) => println!("minic: report written to {}", report_path.display()),
        Err(error) => eprintln!("minic: warning: cannot write report: {error}"),
    }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.is_empty() || args.iter().any(|arg| arg == "-h" || arg == "--help") {
        print_usage();
        return if args.is_empty() {
            ExitCode::from(2)
        } else {
            ExitCode::SUCCESS
        };
    }
    if args[0] != "run" {
        eprintln!(
            "minic: error: unknown command '{}' (expected 'run')\n",
            args[0]
        );
        print_usage();
        return ExitCode::from(2);
    }

    let mut input: Option<String> = None;
    let mut out_dir: Option<String> = None;
    let mut no_opt = false;
    let mut minicc: Option<String> = None;
    let mut minivm: Option<String> = None;
    let mut index = 1;
    while index < args.len() {
        match args[index].as_str() {
            "--out-dir" => {
                index += 1;
                out_dir = args.get(index).cloned();
                if out_dir.is_none() {
                    eprintln!("minic: error: --out-dir requires a directory");
                    return ExitCode::from(2);
                }
            }
            "--no-opt" => no_opt = true,
            "--minicc" => {
                index += 1;
                minicc = args.get(index).cloned();
                if minicc.is_none() {
                    eprintln!("minic: error: --minicc requires a path");
                    return ExitCode::from(2);
                }
            }
            "--minivm" => {
                index += 1;
                minivm = args.get(index).cloned();
                if minivm.is_none() {
                    eprintln!("minic: error: --minivm requires a path");
                    return ExitCode::from(2);
                }
            }
            other if other.starts_with("--") => {
                eprintln!("minic: error: unknown option '{other}'");
                return ExitCode::from(2);
            }
            other => {
                if input.is_some() {
                    eprintln!("minic: error: unexpected extra argument '{other}'");
                    return ExitCode::from(2);
                }
                input = Some(other.to_string());
            }
        }
        index += 1;
    }
    let (input, out_dir) = match (input, out_dir) {
        (Some(input), Some(out_dir)) => (input, out_dir),
        (Some(_), None) => {
            eprintln!("minic: error: missing --out-dir <DIR>");
            return ExitCode::from(2);
        }
        _ => {
            eprintln!("minic: error: missing input file\n");
            print_usage();
            return ExitCode::from(2);
        }
    };

    let input_path = PathBuf::from(&input);
    let out_dir_path = PathBuf::from(&out_dir);
    if let Err(error) = std::fs::create_dir_all(&out_dir_path) {
        eprintln!("minic: error: cannot create output directory: {error}");
        return ExitCode::from(2);
    }

    // 1. 编译：minicc compile input.mc --out-dir dir [--no-opt]
    let minicc_path = locate_tool(minicc.as_deref(), "MINICC", "minicc");
    let mut compile_args = vec![
        "compile".to_string(),
        input.clone(),
        "--out-dir".to_string(),
        out_dir.clone(),
    ];
    if no_opt {
        compile_args.push("--no-opt".to_string());
    }
    if let Err((message, code)) = run_command(&minicc_path, &compile_args, "minicc") {
        eprintln!("minic: [minicc] {message}");
        return code;
    }

    // 2. 执行：minivm <asm> --map <map> --output <result>
    let asm_path = match find_assembly(&out_dir_path, &input_path) {
        Some(path) => path,
        None => {
            eprintln!("minic: error: no .asm produced in '{}'", out_dir);
            return ExitCode::from(2);
        }
    };
    let stem = asm_path
        .file_stem()
        .unwrap_or_default()
        .to_string_lossy()
        .into_owned();
    let map_path = out_dir_path.join(format!("{stem}.map.json"));
    let result_path = out_dir_path.join(format!("{stem}.result.json"));
    let trace_path = out_dir_path.join(format!("{stem}.trace.jsonl"));

    let minivm_path = locate_tool(minivm.as_deref(), "MINIVM", "minivm");
    let mut vm_args = vec![asm_path.to_string_lossy().into_owned()];
    if map_path.is_file() {
        vm_args.push("--map".to_string());
        vm_args.push(map_path.to_string_lossy().into_owned());
    }
    vm_args.push("--output".to_string());
    vm_args.push(result_path.to_string_lossy().into_owned());
    vm_args.push("--trace".to_string());
    vm_args.push(trace_path.to_string_lossy().into_owned());
    if let Err((message, code)) = run_command(&minivm_path, &vm_args, "minivm") {
        eprintln!("minic: [minivm] {message}");
        generate_report(&out_dir_path, &input_path, &asm_path, &result_path);
        return code;
    }

    // 3. 汇总展示页
    generate_report(&out_dir_path, &input_path, &asm_path, &result_path);
    ExitCode::SUCCESS
}
