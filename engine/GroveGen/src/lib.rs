//! Grove Studio's tree generator and game export, headless (GROVE-INGAME-GEN).
//!
//! The modules are Grove Studio's own (`src/*.rs` of https://github.com/koosoli/grove-studio, local branch
//! claude/grove-all 8d45ba8), kept as close to verbatim as possible so a diff against the generator stays small:
//! only the editor's macroquad re-export of glam is replaced by [`mq`], and the preview bridge is cut down to the
//! two leaf-texture helpers the export calls. The GUI, the WebGPU preview, grass, garden and MCP server are not
//! part of it.
#![recursion_limit = "256"]
#![allow(dead_code, clippy::all)]

/// Stands in for `macroquad::prelude`: the generator only uses its glam re-export (vectors and matrices), which is
/// glam 0.27 with `scalar-math` -- the exact types and arithmetic of Grove Studio's build.
pub mod mq {
    pub use glam027::*;
}

pub mod agent;
pub mod bakedvis;
pub mod branch_wind;
pub mod catalog;
pub mod detmath;
pub mod gamelod;
pub mod log;
pub mod mips;
pub mod poseidon;
pub mod preview;
pub mod reed;
pub mod reference;
pub mod tree;
pub mod twigs;
