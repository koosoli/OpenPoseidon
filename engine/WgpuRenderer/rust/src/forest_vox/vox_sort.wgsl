// VOX-SORT (forest_vox/mod.rs, WGR_FOREST_VOX_SORT=0 off): a counting sort of the voxel-forest list by the
// distance bucket vox_select filed for each entry (cull.wgsl), so the blocks draw front to back.
//   vs_prefix  (one workgroup): exclusive scan of the bucket counts into the cursors, counts zeroed for the next
//              frame, the scatter's indirect dispatch and the total.
//   vs_scatter (one thread per entry): each entry to its bucket's next free place.
// Order inside a bucket is the atomics' (arbitrary, as the whole list was before).

const BUCKETS: u32 = 1024u;      // cull.wgsl VOX_SORT_BUCKETS
const PER_THREAD: u32 = 4u;      // BUCKETS / workgroup size
const WG: u32 = 256u;

// [0, BUCKETS) counts, [BUCKETS, 2 BUCKETS) cursors, [2 BUCKETS] the switch word (CPU), [2 BUCKETS + 1] total
@group(0) @binding(0) var<storage, read_write> bucket: array<atomic<u32>>;
@group(0) @binding(1) var<storage, read> tmp_idx: array<u32>;
@group(0) @binding(2) var<storage, read> tmp_key: array<u32>;
@group(0) @binding(3) var<storage, read_write> sorted: array<u32>;
// the scatter's DispatchIndirectArgs [x, y, z]
@group(0) @binding(4) var<storage, read_write> scatter_args: array<u32>;

var<workgroup> partial: array<u32, 256>;

@compute @workgroup_size(256)
fn vs_prefix(@builtin(local_invocation_id) lid: vec3<u32>) {
    let t = lid.x;
    var c: array<u32, 4>;
    var sum = 0u;
    for (var i = 0u; i < PER_THREAD; i++) {
        c[i] = atomicLoad(&bucket[t * PER_THREAD + i]);
        sum += c[i];
    }
    partial[t] = sum;
    workgroupBarrier();
    // Hillis-Steele inclusive scan over the 256 thread sums
    for (var off = 1u; off < WG; off = off * 2u) {
        var v = partial[t];
        if (t >= off) {
            v += partial[t - off];
        }
        workgroupBarrier();
        partial[t] = v;
        workgroupBarrier();
    }
    var run = partial[t] - sum; // exclusive
    for (var i = 0u; i < PER_THREAD; i++) {
        let b = t * PER_THREAD + i;
        atomicStore(&bucket[BUCKETS + b], run);
        atomicStore(&bucket[b], 0u);
        run += c[i];
    }
    if (t == WG - 1u) {
        let total = partial[t];
        atomicStore(&bucket[2u * BUCKETS + 1u], total);
        scatter_args[0] = (total + WG - 1u) / WG;
        scatter_args[1] = 1u;
        scatter_args[2] = 1u;
    }
}

@compute @workgroup_size(256)
fn vs_scatter(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x;
    if (i >= atomicLoad(&bucket[2u * BUCKETS + 1u])) {
        return;
    }
    let k = min(tmp_key[i], BUCKETS - 1u);
    let pos = atomicAdd(&bucket[BUCKETS + k], 1u);
    if (pos < arrayLength(&sorted)) {
        sorted[pos] = tmp_idx[i];
    }
}
