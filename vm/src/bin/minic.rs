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

/// 在结果目录中定位目标汇编：优先 program.asm，其次 <源文件主干>.asm，最后取第一个 .asm。
fn find_assembly(out_dir: &Path, input: &Path) -> Option<PathBuf> {
    let default_asm = out_dir.join("program.asm");
    if default_asm.is_file() {
        return Some(default_asm);
    }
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
/// 产出为完全离线的单文件页面（内联 CSS/JS，SVG 以相对路径引用）。
fn generate_report(
    out_dir: &Path,
    input: &Path,
    asm_path: Option<&Path>,
    result_path: Option<&Path>,
    no_opt: bool,
) {
    const CSS: &str = r##"
:root{--bg:#f4f6f8;--card:#fff;--ink:#1f2328;--muted:#66707b;--line:#e2e6ea;
--accent:#2563eb;--accent-soft:#eff4ff;--ok:#15803d;--ok-bg:#ecfdf3;--ok-line:#bbe7c8;
--err:#b42318;--err-bg:#fef3f2;--err-line:#fecdca;--code:#f6f8fa;--code-line:#d6dbe1}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--ink);
font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC","Hiragino Sans GB","Microsoft YaHei",sans-serif;
line-height:1.6}
.wrap{max-width:1080px;margin:0 auto;padding:0 20px 64px}
.hero{background:linear-gradient(135deg,#1e40af,#2563eb 55%,#3b82f6);color:#fff;padding:40px 20px 32px}
.hero-inner{max-width:1080px;margin:0 auto}
.hero h1{margin:0 0 8px;font-size:28px;letter-spacing:.5px}
.hero .sub{margin:0;opacity:.85;font-size:14px}
.chips{margin-top:14px;display:flex;flex-wrap:wrap;gap:8px}
.chip{background:rgba(255,255,255,.14);border:1px solid rgba(255,255,255,.25);
border-radius:999px;padding:4px 12px;font-size:13px}
.chip code{background:none;color:#fff;font-family:ui-monospace,Consolas,monospace}
nav.toc{position:sticky;top:0;z-index:10;background:rgba(255,255,255,.97);
border-bottom:1px solid var(--line)}
nav.toc .bar{max-width:1080px;margin:0 auto;padding:8px 20px;display:flex;align-items:center;
gap:2px;overflow-x:auto}
nav.toc a{white-space:nowrap;text-decoration:none;color:var(--ink);font-size:13.5px;
padding:6px 10px;border-radius:8px}
nav.toc a:hover{background:var(--accent-soft);color:var(--accent)}
nav.toc .spacer{flex:1;min-width:8px}
.btn{border:1px solid var(--line);background:#fff;border-radius:8px;padding:5px 12px;
font-size:13px;cursor:pointer;color:var(--ink);white-space:nowrap}
.btn:hover{border-color:var(--accent);color:var(--accent)}
section.card{background:var(--card);border:1px solid var(--line);border-radius:12px;
padding:22px 24px;margin-top:22px;scroll-margin-top:64px}
h2{font-size:19px;margin:0 0 14px;display:flex;align-items:center;gap:10px;flex-wrap:wrap}
h3{font-size:15.5px;margin:18px 0 10px}
.stage{font-size:12px;font-weight:600;color:var(--accent);background:var(--accent-soft);
border-radius:6px;padding:2px 8px;letter-spacing:.5px;flex:none}
.muted{color:var(--muted);font-size:13.5px}
.stats{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:12px;margin-top:16px}
.stat{border:1px solid var(--line);border-radius:10px;padding:12px 14px;background:#fbfcfd}
.stat .k{font-size:12.5px;color:var(--muted);margin-bottom:4px}
.stat .v{font-size:22px;font-weight:700}
.stat .s{font-size:12px;color:var(--muted);margin-top:2px}
.badge{display:inline-block;border-radius:999px;padding:4px 14px;font-size:14px;font-weight:600}
.badge.ok{color:var(--ok);background:var(--ok-bg);border:1px solid var(--ok-line)}
.badge.err{color:var(--err);background:var(--err-bg);border:1px solid var(--err-line)}
pre.code{background:var(--code);border:1px solid var(--code-line);border-radius:8px;
padding:12px 14px;overflow:auto;font-size:13px;line-height:1.55;
font-family:ui-monospace,SFMono-Regular,"SF Mono",Consolas,"Liberation Mono",monospace;
counter-reset:cl;margin:10px 0}
pre.code .cl{display:block;min-height:1.55em;counter-increment:cl;white-space:pre}
pre.code .cl::before{content:counter(cl);display:inline-block;width:2.6em;margin-right:1em;
color:#9aa4b2;text-align:right;user-select:none;border-right:1px solid var(--code-line);
padding-right:.7em}
table{border-collapse:collapse;width:100%;font-size:14px}
th,td{border:1px solid var(--line);padding:7px 12px;text-align:left}
th{background:#f2f5f8;font-weight:600}
tbody tr:nth-child(even){background:#fafbfc}
details{border:1px solid var(--line);border-radius:10px;padding:0;margin:12px 0;background:#fff}
details>summary{cursor:pointer;padding:10px 14px;font-weight:600;font-size:14px;list-style:none;
display:flex;align-items:center;gap:8px}
details>summary::before{content:"\25B8";color:var(--accent);font-size:12px}
details[open]>summary::before{content:"\25BE"}
details>summary:hover{background:#f6f8fb}
details>summary:first-child{border-radius:10px}
details>:not(summary){margin-left:14px;margin-right:14px}
details>:last-child{margin-bottom:14px}
.alert{border:1px solid var(--err-line);background:var(--err-bg);border-radius:10px;
padding:12px 16px;color:var(--err);margin:12px 0}
.alert .loc{font-size:13px;margin-top:4px;font-family:ui-monospace,Consolas,monospace}
.compare{display:grid;grid-template-columns:1fr 1fr;gap:16px}
@media(max-width:860px){.compare{grid-template-columns:1fr}}
.panel{border:1px solid var(--line);border-radius:10px;padding:14px;background:#fbfcfd;min-width:0}
.panel h3{margin-top:0}
.fig{border:1px solid var(--line);border-radius:10px;background:#fff;padding:14px;text-align:center}
.fig a{display:block;overflow-x:auto}
.fig img{max-width:100%;height:auto}
.fig .cap{font-size:12.5px;color:var(--muted);margin:8px 0 0}
footer{margin-top:36px;text-align:center;color:var(--muted);font-size:12.5px}
"##;
    const JS: &str = r#"
(function(){
  function setAll(open){
    document.querySelectorAll("details").forEach(function(d){d.open=open;});
  }
  var ex=document.getElementById("expand-all");
  var cl=document.getElementById("collapse-all");
  if(ex){ex.addEventListener("click",function(){setAll(true);});}
  if(cl){cl.addEventListener("click",function(){setAll(false);});}
})();
"#;

    let errors_text = read_text(&out_dir.join("errors.json"));
    let compile_errors = errors_text
        .as_deref()
        .and_then(|text| serde_json::from_str::<serde_json::Value>(text).ok())
        .and_then(|value| value.get("errors").and_then(|arr| arr.as_array()).cloned())
        .unwrap_or_default();

    let result_text = result_path.and_then(read_text);
    let result_json = result_text
        .as_deref()
        .and_then(|text| serde_json::from_str::<serde_json::Value>(text).ok());
    let exec_ok: Option<bool> = match &result_json {
        Some(value) => Some(value.get("status").and_then(|s| s.as_str()) == Some("ok")),
        None => result_text
            .as_deref()
            .map(|text| text.contains("\"status\": \"ok\"") || text.contains("\"status\":\"ok\"")),
    };
    let steps = result_json
        .as_ref()
        .and_then(|value| value.get("steps"))
        .and_then(|value| value.as_u64());
    let variables = result_json
        .as_ref()
        .and_then(|value| value.get("variables"))
        .and_then(|value| value.as_array())
        .cloned()
        .unwrap_or_default();
    let error = result_json
        .as_ref()
        .and_then(|value| value.get("error"))
        .filter(|value| !value.is_null())
        .cloned();

    let opt_stats = read_text(&out_dir.join("program.opt.json"))
        .and_then(|text| serde_json::from_str::<serde_json::Value>(&text).ok());
    let asm_text = asm_path.and_then(read_text);
    let asm_instructions = asm_text
        .as_deref()
        .map(|text| text.lines().filter(|line| !line.trim().is_empty()).count());
    let (tac_value, tac_sub) = if no_opt {
        ("—".to_string(), "以 --no-opt 关闭优化编译".to_string())
    } else {
        match &opt_stats {
            Some(stats) => {
                let before = stats.get("instructions_before").and_then(|v| v.as_u64());
                let after = stats.get("instructions_after").and_then(|v| v.as_u64());
                match (before, after) {
                    (Some(before), Some(after)) if before >= after => (
                        format!("{before} → {after}"),
                        format!("减少 {} 条 TAC 指令", before - after),
                    ),
                    _ => ("—".to_string(), "优化统计不可用".to_string()),
                }
            }
            None => ("—".to_string(), "未找到优化统计文件".to_string()),
        }
    };

    let mut html = String::new();
    html.push_str("<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n<meta charset=\"UTF-8\">\n");
    html.push_str("<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n");
    html.push_str("<title>MiniC 编译流程报告</title>\n");
    html.push_str("<style>");
    html.push_str(CSS);
    html.push_str("</style>\n</head>\n<body>\n");

    html.push_str("<header class=\"hero\">\n<div class=\"hero-inner\">\n");
    html.push_str("<h1>MiniC 编译流程报告</h1>\n");
    html.push_str("<p class=\"sub\">端到端编译流水线演示：词法 → 语法 → 语义 → TAC → CFG 优化 → 目标代码 → 虚拟机执行</p>\n");
    html.push_str("<div class=\"chips\">\n");
    html.push_str(&format!(
        "<span class=\"chip\">源文件：<code>{}</code></span>\n",
        escape_html(&input.display().to_string())
    ));
    html.push_str(&format!(
        "<span class=\"chip\">优化模式：{}</span>\n",
        if no_opt {
            "未启用优化（--no-opt）"
        } else {
            "启用优化"
        }
    ));
    html.push_str("</div>\n</div>\n</header>\n");

    html.push_str("<nav class=\"toc\">\n<div class=\"bar\">\n");
    for (label, anchor) in [
        ("总览", "#overview"),
        ("1 源程序", "#sec-source"),
        ("2 词法", "#sec-lex"),
        ("3 语法", "#sec-syntax"),
        ("4 语义", "#sec-semantic"),
        ("5 TAC", "#sec-tac"),
        ("6 CFG 与优化", "#sec-cfg"),
        ("7 目标代码", "#sec-asm"),
        ("8 执行结果", "#sec-result"),
    ] {
        html.push_str(&format!("<a href=\"{anchor}\">{label}</a>\n"));
    }
    html.push_str("<span class=\"spacer\"></span>\n");
    html.push_str("<button class=\"btn\" id=\"expand-all\" type=\"button\">展开全部</button>\n");
    html.push_str("<button class=\"btn\" id=\"collapse-all\" type=\"button\">收起全部</button>\n");
    html.push_str("</div>\n</nav>\n<div class=\"wrap\">\n");

    html.push_str("<section class=\"card\" id=\"overview\">\n<h2>总览</h2>\n");
    let (status_badge, status_class) = if !compile_errors.is_empty() {
        ("编译失败", "err")
    } else {
        match exec_ok {
            Some(true) => ("执行成功", "ok"),
            Some(false) => ("执行失败", "err"),
            None => ("未执行", "err"),
        }
    };
    html.push_str("<div class=\"stats\">\n");
    push_stat(
        &mut html,
        "执行状态",
        &format!("<span class=\"badge {status_class}\">{status_badge}</span>"),
        "",
    );
    push_stat(
        &mut html,
        "执行步数",
        &steps.map_or_else(|| "—".to_string(), |s| s.to_string()),
        "虚拟机目标指令步",
    );
    push_stat(
        &mut html,
        "最终变量数",
        &variables.len().to_string(),
        "main 最外层作用域变量",
    );
    push_stat(&mut html, "TAC 优化（前 → 后）", &tac_value, &tac_sub);
    push_stat(
        &mut html,
        "目标指令数",
        &asm_instructions.map_or_else(|| "—".to_string(), |n| n.to_string()),
        "目标汇编非空行",
    );
    html.push_str("</div>\n");
    if !compile_errors.is_empty() {
        html.push_str(&compile_errors_html(&compile_errors));
        if let Some(text) = &errors_text {
            push_details(
                &mut html,
                "原始编译错误 JSON（errors.json）",
                false,
                &numbered_code(&pretty_json(text)),
            );
        }
    }
    html.push_str("</section>\n");

    if let Some(source_text) = read_text(input) {
        push_section(&mut html, "sec-source", "阶段 1", "源程序");
        html.push_str(&numbered_code(&source_text));
        html.push_str("</section>\n");
    }

    if let Some(tokens_text) = read_text(&out_dir.join("tokens.json")) {
        push_section(&mut html, "sec-lex", "阶段 2", "词法分析 · Token 流");
        let formatted = pretty_json(&tokens_text);
        push_details(
            &mut html,
            &format!("查看 Token 流 JSON（{} 行）", formatted.lines().count()),
            false,
            &numbered_code(&formatted),
        );
        html.push_str("</section>\n");
    }

    push_section(&mut html, "sec-syntax", "阶段 3", "语法分析 · AST");
    if let Some(ast_text) = read_text(&out_dir.join("ast.json")) {
        let formatted = pretty_json(&ast_text);
        push_details(
            &mut html,
            &format!("查看 AST JSON（{} 行）", formatted.lines().count()),
            false,
            &numbered_code(&formatted),
        );
    }
    if out_dir.join("ast.svg").is_file() {
        html.push_str(&figure_html(
            "ast.svg",
            "AST 图",
            "点击查看原图（新标签页打开）",
        ));
    }
    html.push_str("</section>\n");

    push_section(&mut html, "sec-semantic", "阶段 4", "语义分析 · 符号表");
    if let Some(symbols_text) = read_text(&out_dir.join("symbols.json")) {
        let formatted = pretty_json(&symbols_text);
        push_details(
            &mut html,
            &format!("查看符号表 JSON（{} 行）", formatted.lines().count()),
            false,
            &numbered_code(&formatted),
        );
    }
    if let Some(checked_text) = read_text(&out_dir.join("checked_ast.json")) {
        push_details(
            &mut html,
            "语义检查后的 AST（checked_ast.json）",
            false,
            &numbered_code(&pretty_json(&checked_text)),
        );
    }
    html.push_str("</section>\n");

    push_section(&mut html, "sec-tac", "阶段 5", "TAC 中间代码");
    html.push_str("<div class=\"compare\">\n");
    let mut panels = Vec::new();
    if let Some(text) = read_text(&out_dir.join("program.tac")) {
        panels.push(("原始 TAC", text));
    }
    if let Some(text) = read_text(&out_dir.join("program.opt.tac")) {
        panels.push(("优化后 TAC", text));
    }
    for (title, text) in &panels {
        html.push_str("<div class=\"panel\">\n");
        html.push_str(&format!("<h3>{}</h3>\n", escape_html(title)));
        html.push_str(&numbered_code(text));
        html.push_str("</div>\n");
    }
    html.push_str("</div>\n");
    if let Some(stats) = &opt_stats {
        let mut table =
            String::from("<table><thead><tr><th>优化项</th><th>数量</th></tr></thead><tbody>");
        for (key, label) in [
            ("instructions_before", "优化前 TAC 指令数"),
            ("instructions_after", "优化后 TAC 指令数"),
            ("blocks_before", "优化前基本块数"),
            ("blocks_after", "优化后基本块数"),
            ("constant_folds", "常量折叠"),
            ("constant_propagations", "常量传播"),
            ("branches_simplified", "分支化简"),
            ("unreachable_blocks_removed", "删除不可达基本块"),
            ("dead_temporary_instructions_removed", "删除死临时变量指令"),
            ("rounds", "优化迭代轮数"),
        ] {
            if let Some(value) = stats.get(key).and_then(|v| v.as_u64()) {
                table.push_str(&format!("<tr><td>{}</td><td>{}</td></tr>", label, value));
            }
        }
        table.push_str("</tbody></table>");
        let mut body = table;
        if let Some(stats_text) = read_text(&out_dir.join("program.opt.json")) {
            body.push_str(&format!(
                "<p class=\"muted\">原始统计 JSON：</p>{}",
                numbered_code(&pretty_json(&stats_text))
            ));
        }
        push_details(&mut html, "优化统计详情（program.opt.json）", false, &body);
    }
    html.push_str("</section>\n");

    push_section(&mut html, "sec-cfg", "阶段 6", "CFG 与控制流优化");
    let mut cfgs = Vec::new();
    if out_dir.join("program.cfg.svg").is_file() {
        cfgs.push(("program.cfg.svg", "原始 CFG"));
    }
    if out_dir.join("program.opt.cfg.svg").is_file() {
        cfgs.push(("program.opt.cfg.svg", "优化后 CFG"));
    }
    if !cfgs.is_empty() {
        html.push_str("<div class=\"compare\">\n");
        for (file, title) in &cfgs {
            html.push_str("<div class=\"panel\">\n");
            html.push_str(&figure_html(file, title, "点击查看原图（新标签页打开）"));
            html.push_str("</div>\n");
        }
        html.push_str("</div>\n");
    }
    html.push_str("</section>\n");

    if let Some(text) = &asm_text {
        push_section(&mut html, "sec-asm", "阶段 7", "目标代码生成");
        html.push_str(&numbered_code(text));
        html.push_str("</section>\n");
    }

    push_section(&mut html, "sec-result", "阶段 8", "执行结果");
    html.push_str(&format!(
        "<p><span class=\"badge {status_class}\">{status_badge}</span></p>\n"
    ));
    if let Some(error) = &error {
        html.push_str(&error_alert_html(error));
    }
    html.push_str("<h3>最终变量</h3>\n");
    html.push_str(&variables_table_html(&variables));
    if let Some(text) = &result_text {
        push_details(
            &mut html,
            "原始 result JSON",
            false,
            &numbered_code(&pretty_json(text)),
        );
    }
    if let Some(asm_path) = asm_path {
        let stem = asm_path.file_stem().unwrap_or_default().to_string_lossy();
        if let Some(trace_text) = read_text(&out_dir.join(format!("{stem}.trace.jsonl"))) {
            const TRACE_LIMIT: usize = 500;
            let lines: Vec<&str> = trace_text.lines().take(TRACE_LIMIT).collect();
            let mut body = numbered_code(&lines.join("\n"));
            if trace_text.lines().count() > TRACE_LIMIT {
                body.push_str(&format!(
                    "<p class=\"muted\">仅显示前 {TRACE_LIMIT} 条轨迹，完整内容见 {}.trace.jsonl。</p>",
                    escape_html(&stem)
                ));
            }
            push_details(
                &mut html,
                &format!("执行轨迹 trace（{} 条）", trace_text.lines().count()),
                false,
                &body,
            );
        }
    }
    html.push_str("</section>\n");

    html.push_str(
        "<footer>MiniC 编译器 · minicc + minivm 自动生成 · 本页面完全离线，无外部依赖</footer>\n",
    );
    html.push_str("</div>\n<script>");
    html.push_str(JS);
    html.push_str("</script>\n</body>\n</html>\n");

    let report_path = out_dir.join("report.html");
    match std::fs::write(&report_path, html) {
        Ok(()) => println!("minic: report written to {}", report_path.display()),
        Err(error) => eprintln!("minic: warning: cannot write report: {error}"),
    }
}

fn push_stat(html: &mut String, label: &str, value: &str, sub: &str) {
    html.push_str("<div class=\"stat\">\n");
    html.push_str(&format!("<div class=\"k\">{}</div>\n", escape_html(label)));
    html.push_str(&format!("<div class=\"v\">{}</div>\n", value));
    if !sub.is_empty() {
        html.push_str(&format!("<div class=\"s\">{}</div>\n", escape_html(sub)));
    }
    html.push_str("</div>\n");
}

fn push_section(html: &mut String, id: &str, stage: &str, title: &str) {
    html.push_str(&format!("<section class=\"card\" id=\"{id}\">\n"));
    html.push_str(&format!(
        "<h2><span class=\"stage\">{}</span>{}</h2>\n",
        escape_html(stage),
        escape_html(title)
    ));
}

fn push_details(html: &mut String, summary: &str, open: bool, body: &str) {
    let open_attr = if open { " open" } else { "" };
    html.push_str(&format!(
        "<details{open_attr}><summary>{}</summary>\n{}</details>\n",
        escape_html(summary),
        body
    ));
}

fn numbered_code(text: &str) -> String {
    let mut out = String::from("<pre class=\"code\">");
    for line in text.lines() {
        out.push_str("<span class=\"cl\">");
        if line.is_empty() {
            out.push('\u{200B}');
        } else {
            out.push_str(&escape_html(line));
        }
        out.push_str("</span>");
    }
    out.push_str("</pre>");
    out
}

fn pretty_json(text: &str) -> String {
    match serde_json::from_str::<serde_json::Value>(text) {
        Ok(value) => serde_json::to_string_pretty(&value).unwrap_or_else(|_| text.to_string()),
        Err(_) => text.to_string(),
    }
}

fn figure_html(file: &str, title: &str, caption: &str) -> String {
    format!(
        "<figure class=\"fig\"><a href=\"{file}\" target=\"_blank\" rel=\"noopener\"\
         ><img src=\"{file}\" alt=\"{title}\"></a>\
         <figcaption class=\"cap\">{title} · {caption}</figcaption></figure>\n",
        file = escape_html(file),
        title = escape_html(title),
        caption = escape_html(caption)
    )
}

fn variables_table_html(variables: &[serde_json::Value]) -> String {
    if variables.is_empty() {
        return "<p class=\"muted\">没有可展示的最终变量。</p>\n".to_string();
    }
    let mut html = String::from(
        "<table><thead><tr><th>变量</th><th>类型</th><th>最终值</th><th>内部名</th></tr></thead><tbody>\n",
    );
    for variable in variables {
        let name = variable
            .get("name")
            .and_then(|value| value.as_str())
            .unwrap_or("—");
        let type_name = variable
            .get("type")
            .and_then(|value| value.as_str())
            .unwrap_or("—");
        let value = variable
            .get("value")
            .map(|value| value.to_string())
            .unwrap_or_else(|| "—".to_string());
        let ir_name = variable
            .get("ir_name")
            .and_then(|value| value.as_str())
            .unwrap_or("—");
        html.push_str(&format!(
            "<tr><td><code>{}</code></td><td>{}</td><td><code>{}</code></td><td><code>{}</code></td></tr>\n",
            escape_html(name),
            escape_html(type_name),
            escape_html(&value),
            escape_html(ir_name)
        ));
    }
    html.push_str("</tbody></table>\n");
    html
}

fn compile_errors_html(errors: &[serde_json::Value]) -> String {
    let mut html = String::new();
    for item in errors {
        let stage = item
            .get("stage")
            .and_then(|value| value.as_str())
            .unwrap_or("unknown");
        let label = match stage {
            "lexer" => "词法错误",
            "parser" => "语法错误",
            "semantic" => "语义错误",
            "ir" => "IR 错误",
            "target" => "目标代码错误",
            _ => "编译错误",
        };
        let message = item
            .get("message")
            .and_then(|value| value.as_str())
            .unwrap_or("未知错误");
        html.push_str(&format!(
            "<div class=\"alert\"><strong>{}（{}）</strong>：{}",
            label,
            escape_html(stage),
            escape_html(message)
        ));
        if let Some(span) = item.get("span") {
            let mut parts: Vec<String> = Vec::new();
            if let Some(file) = span.get("file").and_then(|value| value.as_str()) {
                parts.push(file.to_string());
            }
            if let Some(line) = span.get("line").and_then(|value| value.as_u64()) {
                let mut position = format!("第 {line} 行");
                if let Some(column) = span.get("column").and_then(|value| value.as_u64()) {
                    position.push_str(&format!("，第 {column} 列"));
                }
                parts.push(position);
            }
            if !parts.is_empty() {
                html.push_str(&format!(
                    "<div class=\"loc\">源位置：{}</div>",
                    escape_html(&parts.join(" · "))
                ));
            }
        }
        html.push_str("</div>\n");
    }
    html
}

fn error_alert_html(error: &serde_json::Value) -> String {
    let category = error
        .get("category")
        .and_then(|value| value.as_str())
        .unwrap_or("");
    let label = match category {
        "runtime" => "运行时错误",
        "target" => "目标代码错误",
        _ => "执行错误",
    };
    let kind = error
        .get("kind")
        .and_then(|value| value.as_str())
        .unwrap_or("unknown");
    let message = error
        .get("message")
        .and_then(|value| value.as_str())
        .unwrap_or("未知错误");
    let mut html = format!(
        "<div class=\"alert\"><strong>{}（{}）</strong>：{}",
        label,
        escape_html(kind),
        escape_html(message)
    );
    if let Some(location) = error.get("location") {
        let mut parts: Vec<String> = Vec::new();
        if let Some(file) = location.get("file").and_then(|value| value.as_str()) {
            parts.push(file.to_string());
        }
        if let Some(line) = location.get("line").and_then(|value| value.as_u64()) {
            let mut position = format!("第 {line} 行");
            if let Some(column) = location.get("column").and_then(|value| value.as_u64()) {
                position.push_str(&format!("，第 {column} 列"));
            }
            parts.push(position);
        }
        if let Some(asm_line) = location.get("asm_line").and_then(|value| value.as_u64()) {
            parts.push(format!("目标指令行 {asm_line}"));
        }
        if !parts.is_empty() {
            html.push_str(&format!(
                "<div class=\"loc\">源位置：{}</div>",
                escape_html(&parts.join(" · "))
            ));
        }
    }
    if let Some(steps) = error.get("steps").and_then(|value| value.as_u64()) {
        html.push_str(&format!("<div class=\"loc\">出错时已执行 {steps} 步</div>"));
    }
    html.push_str("</div>\n");
    html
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
        generate_report(&out_dir_path, &input_path, None, None, no_opt);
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
        generate_report(
            &out_dir_path,
            &input_path,
            Some(asm_path.as_path()),
            Some(result_path.as_path()),
            no_opt,
        );
        return code;
    }

    // 3. 汇总展示页
    generate_report(
        &out_dir_path,
        &input_path,
        Some(asm_path.as_path()),
        Some(result_path.as_path()),
        no_opt,
    );
    ExitCode::SUCCESS
}
