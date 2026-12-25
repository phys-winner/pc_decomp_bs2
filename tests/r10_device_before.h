/* The binding methods of render10/r10_device.c as they were before the early exits and direct entries for the native
 * engine leaves: the reference of the differential tests. Included behind r10_device.c. */
#ifndef R10_DEVICE_BEFORE_H
#define R10_DEVICE_BEFORE_H
static void old_set_cbs(r10_device *d, r10_stage_state *s, uint32_t dirty, uint32_t start, uint32_t num, uint32_t array)
{
    for (uint32_t i = 0; i < num && start + i < R10_CB_SLOTS; ++i) {
        uint32_t g = array ? MEM32(array + 4 * i) : 0;
        r10_resource *r = g ? r10_resource_from(g) : NULL;
        if (r != s->cb[start + i]) { SET_REF(s->cb[start + i], r); d->st.dirty |= dirty; }
    }
}

static void old_set_srvs(r10_device *d, r10_stage_state *s, uint32_t dirty, const char *stage, uint32_t start, uint32_t num, uint32_t array)
{
    for (uint32_t i = 0; i < num && start + i < R10_SRV_SLOTS; ++i) {
        uint32_t g = array ? MEM32(array + 4 * i) : 0;
        r10_view *v = NULL;
        if (g) {
            r10_object *o = (r10_object *)void_com_host(g);
            if (o->kind != R10_KIND_SRV) {
                static struct { uint32_t guest; r10_kind kind; } logged[8];
                static unsigned logged_count;
                int seen = 0;
                for (unsigned n = 0; n < logged_count; ++n)
                    if (logged[n].guest == g && logged[n].kind == o->kind) { seen = 1; break; }
                if (!seen && logged_count < 8) {
                    logged[logged_count].guest = g;
                    logged[logged_count++].kind = o->kind;
                    R10_LOG("%s shader resource slot %u expected kind %d, got kind %d object %08X; binding NULL",
                            stage, start + i, R10_KIND_SRV, o->kind, g);
                }
            } else v = (r10_view *)o;
        }
        if (v && bound_as_target(d, v)) {
            static unsigned logged;
            if (logged++ < 8) R10_LOG("shader resource slot %u views a bound render target: set to NULL (D3D10 hazard rule)", start + i);
            v = NULL;
        }
        if (v != s->srv[start + i]) { SET_REF(s->srv[start + i], v); d->st.dirty |= dirty; }
        if (v && start + i + 1 > s->srv_max) s->srv_max = start + i + 1;
    }
    while (s->srv_max && !s->srv[s->srv_max - 1]) --s->srv_max;
}

static void old_set_samplers(r10_device *d, r10_stage_state *s, uint32_t dirty, uint32_t start, uint32_t num, uint32_t array)
{
    for (uint32_t i = 0; i < num && start + i < R10_SAMPLER_SLOTS; ++i) {
        uint32_t g = array ? MEM32(array + 4 * i) : 0;
        r10_state_object *v = g ? (r10_state_object *)r10_object_from(g, R10_KIND_SAMPLER) : NULL;
        if (v != s->sampler[start + i]) { SET_REF(s->sampler[start + i], v); d->st.dirty |= dirty; }
    }
}
COM_METHOD(old, VSSetConstantBuffers, 4) { r10_device *d = dev(); old_set_cbs(d, &d->st.vs, R10_DIRTY_VS_CB, ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, VSSetShaderResources, 4) { r10_device *d = dev(); old_set_srvs(d, &d->st.vs, R10_DIRTY_VS_RESOURCES, "VS", ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, VSSetSamplers, 4) { r10_device *d = dev(); old_set_samplers(d, &d->st.vs, R10_DIRTY_VS_RESOURCES, ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, PSSetConstantBuffers, 4) { r10_device *d = dev(); old_set_cbs(d, &d->st.ps, R10_DIRTY_PS_CB, ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, PSSetShaderResources, 4) { r10_device *d = dev(); old_set_srvs(d, &d->st.ps, R10_DIRTY_PS_RESOURCES, "PS", ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, PSSetSamplers, 4) { r10_device *d = dev(); old_set_samplers(d, &d->st.ps, R10_DIRTY_PS_RESOURCES, ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, GSSetConstantBuffers, 4) { r10_device *d = dev(); old_set_cbs(d, &d->st.gs, 0, ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, GSSetShaderResources, 4) { r10_device *d = dev(); old_set_srvs(d, &d->st.gs, 0, "GS", ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, GSSetSamplers, 4) { r10_device *d = dev(); old_set_samplers(d, &d->st.gs, 0, ARG(1), ARG(2), ARG(3)); return 0; }
COM_METHOD(old, IASetInputLayout, 2)
{
    r10_device *d = dev();
    r10_layout *l = ARG(1) ? (r10_layout *)r10_object_from(ARG(1), R10_KIND_LAYOUT) : NULL;
    if (l != d->st.layout) { SET_REF(d->st.layout, l); d->st.dirty |= R10_DIRTY_LAYOUT; }
    return 0;
}
COM_METHOD(old, IASetVertexBuffers, 6)
{
    r10_device *d = dev();
    uint32_t start = ARG(1), num = ARG(2), buffers = ARG(3), strides = ARG(4), offsets = ARG(5);
    for (uint32_t i = 0; i < num && start + i < R10_VB_SLOTS; ++i) {
        uint32_t g = buffers ? MEM32(buffers + 4 * i) : 0;
        r10_resource *r = g ? r10_resource_from(g) : NULL;
        uint32_t stride = strides ? MEM32(strides + 4 * i) : 0, offset = offsets ? MEM32(offsets + 4 * i) : 0;
        if (r != d->st.vb[start + i].buf || stride != d->st.vb[start + i].stride || offset != d->st.vb[start + i].offset) {
            SET_REF(d->st.vb[start + i].buf, r);
            d->st.vb[start + i].stride = stride;
            d->st.vb[start + i].offset = offset;
            d->st.dirty |= R10_DIRTY_VB;
        }
    }
    return 0;
}
COM_METHOD(old, IASetIndexBuffer, 4)
{
    r10_device *d = dev();
    r10_resource *r = ARG(1) ? r10_resource_from(ARG(1)) : NULL;
    const int changed = r != d->st.ib || d->st.ib_format != ARG(2) || d->st.ib_offset != ARG(3);
    SET_REF(d->st.ib, r);
    d->st.ib_format = ARG(2);
    d->st.ib_offset = ARG(3);
    if (changed) d->st.dirty |= R10_DIRTY_IB;       /* was set without a change as well; the backends look at the buffer, not at the bit */
    return 0;
}
COM_METHOD(old, IASetPrimitiveTopology, 2)
{
    r10_device *d = dev();
    if (d->st.topology != ARG(1)) { d->st.topology = ARG(1); d->st.dirty |= R10_DIRTY_TOPOLOGY; }
    return 0;
}
COM_METHOD(old, OMSetBlendState, 4)
{
    r10_device *d = dev();
    r10_state_object *s = ARG(1) ? (r10_state_object *)r10_object_from(ARG(1), R10_KIND_BLEND) : NULL;
    if (s != d->st.blend) { SET_REF(d->st.blend, s); d->st.dirty |= R10_DIRTY_BLEND; }
    float f[4] = { 1, 1, 1, 1 };
    if (ARG(2)) memcpy(f, GPTR(ARG(2)), 16);
    if (memcmp(f, d->st.blend_factor, 16)) { memcpy(d->st.blend_factor, f, 16); d->st.dirty |= R10_DIRTY_BLEND_FACTOR; }
    if (d->st.sample_mask != ARG(3)) { d->st.sample_mask = ARG(3); d->st.dirty |= R10_DIRTY_BLEND; }
    return 0;
}
COM_METHOD(old, OMSetDepthStencilState, 3)
{
    r10_device *d = dev();
    r10_state_object *s = ARG(1) ? (r10_state_object *)r10_object_from(ARG(1), R10_KIND_DEPTH) : NULL;
    if (s != d->st.depth) { SET_REF(d->st.depth, s); d->st.dirty |= R10_DIRTY_DEPTH; }
    if (d->st.stencil_ref != ARG(2)) { d->st.stencil_ref = ARG(2); d->st.dirty |= R10_DIRTY_STENCIL_REF; }
    return 0;
}
COM_METHOD(old, RSSetState, 2)
{
    r10_device *d = dev();
    r10_state_object *s = ARG(1) ? (r10_state_object *)r10_object_from(ARG(1), R10_KIND_RASTER) : NULL;
    if (s != d->st.raster) { SET_REF(d->st.raster, s); d->st.dirty |= R10_DIRTY_RASTER; }
    return 0;
}
COM_METHOD(old, VSSetShader, 2)
{
    r10_device *d = dev();
    r10_shader *s = ARG(1) ? (r10_shader *)r10_object_from(ARG(1), R10_KIND_VS) : NULL;
    if (s != d->st.vs.shader) { SET_REF(d->st.vs.shader, s); d->st.dirty |= R10_DIRTY_SHADERS; }
    return 0;
}
COM_METHOD(old, PSSetShader, 2)
{
    r10_device *d = dev();
    r10_shader *s = ARG(1) ? (r10_shader *)r10_object_from(ARG(1), R10_KIND_PS) : NULL;
    if (s != d->st.ps.shader) { SET_REF(d->st.ps.shader, s); d->st.dirty |= R10_DIRTY_SHADERS; }
    return 0;
}
#endif
