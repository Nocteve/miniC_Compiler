//! MiniC 寄存器目标虚拟机（cminus-reg-v1）。
//!
//! 模块划分依据《系统架构与模块接口设计》：
//! - [`assembly`]：目标文件解析与加载期检查；
//! - [`machine`]：取指、译码、执行，寄存器、存储单元、标签与运行时错误；
//! - [`result`]：源位置映射、最终变量、执行轨迹与 JSON 结果。

pub mod assembly;
pub mod machine;
pub mod mce;
pub mod result;
pub mod shell;

pub use assembly::{parse_assembly, Assembly, LoadError};
pub use machine::{
    execute, execute_io, ByteInput, ByteOutput, ErrorCategory, ExecError, ExecOutcome, Memory,
    Status, StdinByteInput, StdoutByteOutput, TraceEvent, DEFAULT_MEMORY_WORDS,
};
pub use mce::{decode_mce, encode_mce, MceError, MCE_MAGIC, MCE_VERSION};
pub use result::{build_result_json, MapFile, DEFAULT_MAX_STEPS};
pub use shell::{assemble_file, run_shell, ProgramLoadError, RunRequest, Runner, PROMPT};
