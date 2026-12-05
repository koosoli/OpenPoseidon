#pragma once

// Thread-role check on every direct `wgr_*(_renderer, ...)` call (the REN-THR-012 class).
//
// Each such call forms an exclusive `&mut` reference to the renderer on the Rust side, the
// same as wgr_render_frame does on the render worker. It is legal on exactly two threads:
//   - the render worker itself (role Render, set in EngineWgpu::RenderThreadMain);
//   - the producer (main) thread while the producer window is open
//     (EngineWgpu::ProducerMayTouchRenderer: from WaitRenderIdle until publish, or always
//     when the render thread is off).
// Anything else -- a TaskPool worker, a streaming thread, the producer between publish and
// the next window -- is a data race with the worker that no frame hash can see. The check is
// the wgpu counterpart of the VBS1 Remastered fork's GL call wrapper (c600e3d,
// VBS1R_THREAD_ASSERTS=2): it reports the site once and passes the handle through unchanged,
// so the call itself and the picture are what they were. POSEIDON_THREAD_ASSERTS=0 skips it.
//
// NOT WRAPPED: wgr_uploader_get. It takes a shared borrow (`&*renderer`) to hand out the
// uploader, the documented handle-free path the producer uses while the worker renders; the
// first boot with the check on flagged it 1190 times, every one of them by design.

#include <Poseidon/Foundation/Threads/ThreadRole.hpp>

namespace Poseidon
{
// Defined in EngineWgpu.cpp, beside the producer-window flag it reads.
bool WgrRendererOwnedHere();
} // namespace Poseidon

#define WGR_OWNED(handle)                                                                                              \
    ([]() {                                                                                                            \
        POSEIDON_ASSERT_ROLE(::Poseidon::WgrRendererOwnedHere(),                                                       \
                             "wgpu renderer handle: render worker, or the producer inside its window (REN-THR-012)"); \
    }(),                                                                                                               \
     (handle))
