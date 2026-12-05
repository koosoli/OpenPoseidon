//! Data shared between the offline builder and the runtime renderer.
//!
//! * [`gpu`] defines the exact memory layout of everything the shaders read.
//! * [`scene`] defines the CPU-side description of a scene.
//! * [`paged`] divides a scene into what stays resident and what loads on demand.
//! * [`file`] stores a paged scene so that its pages can be read one at a time.

pub mod file;
pub mod gpu;
pub mod paged;
pub mod scene;

pub use gpu::{unpack_triangle, PackedCluster, PackedNode, PackedVertex};
pub use paged::{LoadedScene, PagedScene};
pub use scene::{
    GameFile, Instance, Light, Material, SceneAsset, Sea, TextureEncoding, TextureLayer, Viewpoint,
    VirtualMesh,
};

/// GROVE-INGAME-GEN determinism (OpenPoseidon): libm instead of the C runtime for transcendental float functions.
pub mod detmath;
