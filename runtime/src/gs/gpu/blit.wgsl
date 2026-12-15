// Smooth edges: how slanted an edge must be (smaller direction part / larger one) and how far along it the blend may reach.
const EDGE_SLANT: f32 = 0.04;
const EDGE_REACH: f32 = 6.0;

struct Blit {
    width: u32,
    height: u32,
    current: u32,
    previous: u32,
    blend: u32,
    out_width: u32,
    out_height: u32,
    options: u32,
    sharpness: f32,
    field: u32,  // bit 0: hardware field parity; bits 8+: internal resolution scale
    same_parity: u32,  // field n-2: motion history; field n-1 above supplies the opposite weave rows
    reserved1: u32,
}

@group(0) @binding(0) var<storage, read> pixels: array<u32>;
@group(0) @binding(1) var<uniform> blit: Blit;
@group(0) @binding(2) var<storage, read_write> field_analysis: array<u32>;

struct VertexOut {
    @builtin(position) position: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn vs(@builtin(vertex_index) i: u32) -> VertexOut {
    let p = vec2<f32>(f32((i << 1u) & 2u), f32(i & 2u));
    var o: VertexOut;
    o.position = vec4<f32>(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = vec2<f32>(p.x, 1.0 - p.y);
    return o;
}

fn texel(base: u32, x: i32, y: i32) -> vec4<f32> {
    let cx = u32(clamp(x, 0, i32(blit.width) - 1));
    let cy = u32(clamp(y, 0, i32(blit.height) - 1));
    return unpack4x8unorm(pixels[base + cy * blit.width + cx]);
}

// Three ways to enlarge the picture to the window (bit 2 below). Sharp (the default of bit 1 = 0): every PS2 pixel stays a hard square and only
// its border blends, the way an emulator shows it. Soft (bit 1): a plain smooth blend between neighbouring pixels everywhere,
// which is closest to what a TV did to the picture. Sharp (bit 2): see sharp_scene.
fn sample(uv: vec2<f32>) -> vec3<f32> {
    let size = vec2<f32>(f32(blit.width), f32(blit.height));
    let t = uv * size;
    var p: vec2<f32>;
    if ((blit.options & 6u) != 0u) {
        p = t - 0.5;
    } else {
        let scale = max(floor(vec2<f32>(f32(blit.out_width), f32(blit.out_height)) / size), vec2<f32>(1.0));
        let d = fract(t) - 0.5;
        let region = 0.5 - 0.5 / scale;
        p = floor(t) + (d - clamp(d, -region, region)) * scale;
    }
    let origin = floor(p);
    let f = p - origin;
    let x = i32(origin.x);
    let y = i32(origin.y);
    let top = mix(scene_texel(x, y), scene_texel(x + 1, y), f.x);
    let bottom = mix(scene_texel(x, y + 1), scene_texel(x + 1, y + 1), f.x);
    return mix(top, bottom, f.y);
}

fn scene(uv: vec2<f32>) -> vec3<f32> {
    return sample(uv);
}

// Catmull-Rom weights (the cubic that passes through every source pixel and has a little overshoot at edges) for the four source
// pixels at offsets -1, 0, 1, 2 around a position with fraction f. Published in 1974; this is the textbook polynomial.
fn catmull_rom(f: f32) -> vec4<f32> {
    let f2 = f * f;
    let f3 = f2 * f;
    return vec4<f32>(-0.5 * f3 + f2 - 0.5 * f, 1.5 * f3 - 2.5 * f2 + 1.0, -1.5 * f3 + 2.0 * f2 + 0.5 * f, 0.5 * f3 - 0.5 * f2);
}

// Bilinear weights over the four source columns (or rows) -1, 0, 1, 2 around the pixel at floor(p), for a position u (in pixels
// from floor(p), between -1 and 2).
fn linear_weights(u: f32) -> vec4<f32> {
    let b = floor(u);
    let t = u - b;
    if (b < 0.0) { return vec4<f32>(1.0 - t, t, 0.0, 0.0); }
    if (b < 1.0) { return vec4<f32>(0.0, 1.0 - t, t, 0.0); }
    return vec4<f32>(0.0, 0.0, 1.0 - t, t);
}

fn row4(a: vec3<f32>, b: vec3<f32>, c: vec3<f32>, d: vec3<f32>, w: vec4<f32>) -> vec3<f32> {
    return a * w.x + b * w.y + c * w.z + d * w.w;
}

// Sharp look: a Catmull-Rom cubic enlargement (text and the health bar keep their edges, unlike a plain blend), then a light
// contrast-adaptive sharpening: the pixel is pushed away from the average of its four neighbours on the screen, less where the
// neighbourhood is already near black or white (so that edges do not get halos). Written from the public description of the idea
// (the amount follows how much room there is to the nearest of 0 and 1), not from any source code.
// The 4x4 source pixels around the position are read once (16 reads; the soft look reads 4) into named variables (an array that is
// indexed while running was slower on the Intel chip), and the cubic and the four neighbour blends are all taken from them.
// With `edges` the edge smoothing follows (edge_aa), and the five source pixels its test reads, which always lie in this 4x4 block,
// are taken from these reads: the same values, without reading them again.
fn sharp_scene(uv: vec2<f32>, edges: bool) -> vec3<f32> {
    let size = vec2<f32>(f32(blit.width), f32(blit.height));
    let p = uv * size - 0.5;
    let origin = floor(p);
    let f = p - origin;
    let x = i32(origin.x);
    let y = i32(origin.y);
    let t00 = scene_texel(x + -1, y + -1);
    let t01 = scene_texel(x + 0, y + -1);
    let t02 = scene_texel(x + 1, y + -1);
    let t03 = scene_texel(x + 2, y + -1);
    let t10 = scene_texel(x + -1, y + 0);
    let t11 = scene_texel(x + 0, y + 0);
    let t12 = scene_texel(x + 1, y + 0);
    let t13 = scene_texel(x + 2, y + 0);
    let t20 = scene_texel(x + -1, y + 1);
    let t21 = scene_texel(x + 0, y + 1);
    let t22 = scene_texel(x + 1, y + 1);
    let t23 = scene_texel(x + 2, y + 1);
    let t30 = scene_texel(x + -1, y + 2);
    let t31 = scene_texel(x + 0, y + 2);
    let t32 = scene_texel(x + 1, y + 2);
    let t33 = scene_texel(x + 2, y + 2);
    // one screen pixel in source pixels (at most one source pixel, so the neighbours stay inside the 4x4 block)
    let d = clamp(size / vec2<f32>(f32(blit.out_width), f32(blit.out_height)), vec2<f32>(0.0), vec2<f32>(0.99));
    let cx = catmull_rom(f.x);
    let cy = catmull_rom(f.y);
    let lx = linear_weights(f.x);
    let ly = linear_weights(f.y);
    let wxm = linear_weights(f.x - d.x);
    let wxp = linear_weights(f.x + d.x);
    let wyn = linear_weights(f.y - d.y);
    let wys = linear_weights(f.y + d.y);
    let c = row4(t00, t01, t02, t03, cx) * cy.x + row4(t10, t11, t12, t13, cx) * cy.y + row4(t20, t21, t22, t23, cx) * cy.z + row4(t30, t31, t32, t33, cx) * cy.w;
    let n = row4(t00, t01, t02, t03, lx) * wyn.x + row4(t10, t11, t12, t13, lx) * wyn.y + row4(t20, t21, t22, t23, lx) * wyn.z + row4(t30, t31, t32, t33, lx) * wyn.w;
    let s = row4(t00, t01, t02, t03, lx) * wys.x + row4(t10, t11, t12, t13, lx) * wys.y + row4(t20, t21, t22, t23, lx) * wys.z + row4(t30, t31, t32, t33, lx) * wys.w;
    let w = row4(t00, t01, t02, t03, wxm) * ly.x + row4(t10, t11, t12, t13, wxm) * ly.y + row4(t20, t21, t22, t23, wxm) * ly.z + row4(t30, t31, t32, t33, wxm) * ly.w;
    let e = row4(t00, t01, t02, t03, wxp) * ly.x + row4(t10, t11, t12, t13, wxp) * ly.y + row4(t20, t21, t22, t23, wxp) * ly.z + row4(t30, t31, t32, t33, wxp) * ly.w;
    let mn = min(min(min(n, s), min(w, e)), c);
    let mx = max(max(max(n, s), max(w, e)), c);
    let amp = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3<f32>(0.0001)), vec3<f32>(0.0), vec3<f32>(1.0)));
    let k = -amp * clamp(blit.sharpness, 0.0, 0.20);
    let sharp = (c + (n + s + w + e) * k) / (1.0 + 4.0 * k);
    if (!edges) { return sharp; }
    // edge_aa's source pixel (the one uv falls in) is the block's (1, 1) or (2, 2) or a mix of the two per axis
    let at = vec2<i32>(floor(uv * size));
    let dx = at.x - x;
    let dy = at.y - y;
    if (dx < 0 || dx > 1 || dy < 0 || dy > 1) { return edge_aa(uv, sharp); }
    let xl = dx == 1;
    let yl = dy == 1;
    // the corners of the 3x3 around it and its middle: block columns dx, dx + 1, dx + 2 and rows dy, dy + 1, dy + 2
    let nw = luma(select(select(t00, t01, xl), select(t10, t11, xl), yl));
    let ne = luma(select(select(t02, t03, xl), select(t12, t13, xl), yl));
    let sw = luma(select(select(t20, t21, xl), select(t30, t31, xl), yl));
    let se = luma(select(select(t22, t23, xl), select(t32, t33, xl), yl));
    let m = luma(select(select(t11, t12, xl), select(t21, t22, xl), yl));
    // (edge_tail reads the plain blend scene(uv) again: the same blend from the block's middle four gave a few window pixels one step
    // apart, PS2_BLIT_CHECK, since the compiler rounds the position's arithmetic differently there)
    return edge_tail(uv, sharp, nw, ne, sw, se, m);
}

fn luma(c: vec3<f32>) -> f32 { return dot(c, vec3<f32>(0.299, 0.587, 0.114)); }

fn temporal_delta(a: vec3<f32>, b: vec3<f32>) -> f32 {
    let d = abs(a - b);
    return max(d.r, max(d.g, d.b));
}

var<workgroup> same_parts: array<u32, 64>;
var<workgroup> shifted_parts: array<u32, 64>;
var<workgroup> far_parts: array<u32, 64>;
var<workgroup> valid_parts: array<u32, 64>;

// A 16 x 16 sample grid is enough to recognize the field layout without a read-back or a full-picture pass. Only pixels
// unchanged from field n-2 vote, so moving objects do not decide it. The four totals are rebuilt by one workgroup per present.
@compute @workgroup_size(64)
fn analyze(@builtin(local_invocation_index) lid: u32) {
    var same_sum = 0u;
    var shifted_sum = 0u;
    var far_sum = 0u;
    var valid = 0u;
    for (var j = 0u; j < 4u; j = j + 1u) {
        let i = lid * 4u + j;
        let gx = i & 15u;
        let gy = i >> 4u;
        let x = i32(2u + (gx * 2u + 1u) * max(blit.width, 4u) / 32u);
        let y = i32(2u + (gy * 2u + 1u) * max(blit.height, 4u) / 32u);
        let c = texel(blit.current, x, y).rgb;
        let old = texel(blit.same_parity, x, y).rgb;
        if (temporal_delta(c, old) > 4.0 / 255.0) { continue; }
        let p = texel(blit.previous, x, y).rgb;
        let scale = i32(max(blit.field >> 8u, 1u));
        let direction = select(1, -1, (blit.field & 1u) != 0u);
        let near = texel(blit.previous, x, y + direction * scale).rgb;
        let far = texel(blit.previous, x, y + direction * 2 * scale).rgb;
        same_sum = same_sum + u32(temporal_delta(c, p) * 255.0 + 0.5);
        shifted_sum = shifted_sum + u32(temporal_delta(c, near) * 255.0 + 0.5);
        far_sum = far_sum + u32(temporal_delta(c, far) * 255.0 + 0.5);
        valid = valid + 1u;
    }
    same_parts[lid] = same_sum;
    shifted_parts[lid] = shifted_sum;
    far_parts[lid] = far_sum;
    valid_parts[lid] = valid;
    workgroupBarrier();
    for (var stride = 32u; stride != 0u; stride = stride >> 1u) {
        if (lid < stride) {
            same_parts[lid] = same_parts[lid] + same_parts[lid + stride];
            shifted_parts[lid] = shifted_parts[lid] + shifted_parts[lid + stride];
            far_parts[lid] = far_parts[lid] + far_parts[lid + stride];
            valid_parts[lid] = valid_parts[lid] + valid_parts[lid + stride];
        }
        workgroupBarrier();
    }
    if (lid == 0u) {
        let same = same_parts[0];
        let shifted = shifted_parts[0];
        let far = far_parts[0];
        let votes = valid_parts[0];
        field_analysis[0] = same;
        field_analysis[1] = shifted;
        field_analysis[2] = votes;
        field_analysis[3] = far;
        // The picture's mode (0 blend, 1 weave, 2 hold the even field) is kept from present to present: weave and hold sit half a
        // console line apart, so a per-present decision that flips on a still menu shook the whole screen. A new mode is taken only
        // after it was seen on 6 presents in a row, and the duplicate test has a margin (65 % to enter hold, 80 % to leave it).
        let mode = field_analysis[4];
        let limit = select(65u, 80u, mode == 2u);
        var seen = 1u;
        if (votes < 16u) { seen = 0u; }
        else if (shifted * 100u < same * limit || far * 100u < same * limit) { seen = 2u; }
        if (seen == mode) {
            field_analysis[6] = 0u;
        } else if (seen == field_analysis[5]) {
            let count = field_analysis[6] + 1u;
            if (count >= 6u) { field_analysis[4] = seen; field_analysis[6] = 0u; } else { field_analysis[6] = count; }
        } else {
            field_analysis[5] = seen;
            field_analysis[6] = 1u;
        }
    }
}

// The colour of one source pixel (no blending between pixels): the cheap read the edge test uses.
fn scene_texel(x: i32, y: i32) -> vec3<f32> {
    let c = texel(blit.current, x, y).rgb;
    if (blit.blend == 0u) { return c; }
    let parity = blit.field & 1u;
    let scale = max(blit.field >> 8u, 1u);
    let shift = i32(blit.reserved1) * i32(scale);
    // Anchor both fields to the even field's vertical coordinate y so even and odd presents never bob up and down.
    // On even frames (parity == 0): current is even (y), previous is odd (shifted by `shift` to align with even).
    // On odd frames  (parity == 1): previous is even (y), current is odd (shifted by `shift` to align with even).
    let even_px = select(c, texel(blit.previous, x, y).rgb, parity != 0u);
    let odd_px = select(texel(blit.previous, x, y + shift).rgb, texel(blit.current, x, y + shift).rgb, parity != 0u);
    let blended = (even_px + odd_px) * 0.5;
    if (blit.blend == 1u) { return blended; }

    // Pure current-field sample anchored to even vertical coordinate y: zero double-frame ghosting or motion blur
    // when running / panning the camera, while staying vertically locked across even and odd fields.
    let cur_aligned = select(even_px, odd_px, parity != 0u);
    let my = select(y, y + shift, parity != 0u);
    let delta = temporal_delta(texel(blit.current, x, my).rgb, texel(blit.same_parity, x, my).rgb);
    let motion = smoothstep(4.0 / 255.0, 16.0 / 255.0, delta);
    let console_row = u32(clamp(y, 0, i32(blit.height) - 1)) / scale;
    let woven = select(odd_px, even_px, (console_row & 1u) == 0u);
    // A repeated half-height picture has a much closer shifted opposite field than a complementary one. The compute pass
    // decides for the whole picture, kept steady over presents (analyze): weave real even/odd detail, or hold the even
    // reference without combing a repeated one; use cur_aligned while too little of the picture is still to tell.
    let mode = field_analysis[4];
    if (mode == 0u) { return cur_aligned; }
    let stable = select(woven, even_px, mode == 2u);
    return mix(stable, cur_aligned, motion);
}

fn edge_aa(uv: vec2<f32>, center: vec3<f32>) -> vec3<f32> {
    // Fast approximate edge AA, evaluated in image space. Flat regions return
    // unchanged, while edge direction controls subpixel reconstruction.
    // The edge test reads the five source pixels around this one (one read each, instead of a smooth
    // blend per neighbour): most of the picture is flat and stops here, so this is what the picture costs.
    let c = vec2<i32>(floor(uv * vec2<f32>(f32(blit.width), f32(blit.height))));
    let nw = luma(scene_texel(c.x - 1, c.y - 1));
    let ne = luma(scene_texel(c.x + 1, c.y - 1));
    let sw = luma(scene_texel(c.x - 1, c.y + 1));
    let se = luma(scene_texel(c.x + 1, c.y + 1));
    let m = luma(scene_texel(c.x, c.y));
    return edge_tail(uv, center, nw, ne, sw, se, m);
}

// The rest of edge_aa from the brightness of the five source pixels.
fn edge_tail(uv: vec2<f32>, center: vec3<f32>, nw: f32, ne: f32, sw: f32, se: f32, m: f32) -> vec3<f32> {
    let texel_step = 1.0 / vec2<f32>(f32(blit.width), f32(blit.height));
    let low = min(m, min(min(nw, ne), min(sw, se)));
    let high = max(m, max(max(nw, ne), max(sw, se)));
    if (high - low < max(0.0312, high * 0.125)) { return center; }
    var direction = vec2<f32>(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
    let reduce = max((nw + ne + sw + se) * 0.03125, 0.0078125);
    // The dotted noise the first version left along hard edges (health bar ends, text) came from here: an edge that is nearly
    // straight up/down or left/right got a direction of up to 8 source pixels, so the blend reached far along the edge and pulled in
    // unrelated dark and bright pixels as dots and ticks. A straight edge has no stairs to smooth, so it is left alone, and the
    // reach along a slanted one is at most EDGE_REACH source pixels.
    let ax = abs(direction.x);
    let ay = abs(direction.y);
    if (min(ax, ay) < max(max(ax, ay) * EDGE_SLANT, reduce)) { return center; }
    direction = clamp(direction / (min(ax, ay) + reduce), vec2<f32>(-EDGE_REACH), vec2<f32>(EDGE_REACH)) * texel_step;
    // The blends along the edge are taken from the plain smooth blend (4 reads each; the cubic would cost 16 each), and what they change
    // against the plain blend at this pixel is added to `center`. For the soft and crisp looks `center` is that blend itself, so the
    // result is the blend along the edge; for Sharp the cubic and the sharpening stay (text stays crisp) and the stairs are smoothed on top.
    let plain = scene(uv);
    let a = 0.5 * (scene(uv - direction / 6.0) + scene(uv + direction / 6.0));
    let b = a * 0.5 + 0.25 * (scene(uv - direction * 0.5) + scene(uv + direction * 0.5));
    let lb = luma(b);
    return center + (select(b, a, lb < low || lb > high) - plain);
}

// A plain smooth blend of the four source pixels around p (in source pixels, from the corner of the first).
fn smooth_at(p: vec2<f32>) -> vec3<f32> {
    let origin = floor(p);
    let f = p - origin;
    let x = i32(origin.x);
    let y = i32(origin.y);
    let top = mix(scene_texel(x, y), scene_texel(x + 1, y), f.x);
    let bottom = mix(scene_texel(x, y + 1), scene_texel(x + 1, y + 1), f.x);
    return mix(top, bottom, f.y);
}

// A picture bigger than the window (an upscaled one in a smaller window): the looks above enlarge, and reading a few source pixels
// per screen pixel skips the rest, which put jagged steps along thin edges such as text. Here every screen pixel is the average of
// the source area it covers (2 to 6 smooth reads each way), the clean reduction that upscaling is for; it needs no edge smoothing.
fn reduced_scene(uv: vec2<f32>) -> vec3<f32> {
    let size = vec2<f32>(f32(blit.width), f32(blit.height));
    let footprint = size / vec2<f32>(f32(blit.out_width), f32(blit.out_height));
    let n = vec2<i32>(clamp(ceil(footprint) + 1.0, vec2<f32>(2.0), vec2<f32>(6.0)));
    let centre = uv * size - 0.5;
    var sum = vec3<f32>(0.0);
    for (var j = 0; j < n.y; j = j + 1) {
        for (var i = 0; i < n.x; i = i + 1) {
            let offset = ((vec2<f32>(f32(i), f32(j)) + 0.5) / vec2<f32>(n) - 0.5) * footprint;
            sum = sum + smooth_at(centre + offset);
        }
    }
    return sum / f32(n.x * n.y);
}

@fragment
fn fs(in: VertexOut) -> @location(0) vec4<f32> {
    var c: vec3<f32>;
    if (blit.width > blit.out_width + blit.out_width / 16u || blit.height > blit.out_height + blit.out_height / 16u) {
        return vec4<f32>(clamp(reduced_scene(in.uv), vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
    }
    if ((blit.options & 4u) != 0u) {
        c = sharp_scene(in.uv, (blit.options & 1u) != 0u);
    } else {
        c = scene(in.uv);
        if ((blit.options & 1u) != 0u) { c = edge_aa(in.uv, c); }
    }
    return vec4<f32>(clamp(c, vec3<f32>(0.0), vec3<f32>(1.0)), 1.0);
}
