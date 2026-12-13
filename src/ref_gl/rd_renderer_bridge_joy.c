#include "rd_renderer_bridge.h"
#include "../ref_gl/gl_local.h"
#include "../ref_gl/gl_rmodel.h"
#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static uint32_t scene_epoch;
static const entity_t *scene_entities;
static uint32_t scene_count;
static rd_scene_binding *scene_bindings;
static uint32_t scene_capacity;
static int services_valid;
static rd_render_lighting_services services;
static const void *light_entity;
static int light_state;
static float light_origin[3];
static const void *normals_entity;
static float (*normals_scratch)[3];
static uint32_t normals_capacity;
static float (*culled_points)[4];
static uint32_t culled_capacity;

static void clear_scene(void)
{
    scene_epoch = 0;
    scene_entities = NULL;
    scene_count = 0;
    services_valid = 0;
    memset(&services, 0, sizeof services);
    light_entity = NULL;
    light_state = RD_LIGHT_ORIGIN_NONE;
    normals_entity = NULL;
}

static int ensure_binding_capacity(uint32_t count)
{
    rd_scene_binding *grown;
    if (count <= scene_capacity)
        return 1;
    grown = (rd_scene_binding *)realloc(scene_bindings, (size_t)count * sizeof *grown);
    if (!grown)
        return 0;
    scene_bindings = grown;
    scene_capacity = count;
    return 1;
}

static int bind_frame(const rd_scene_frame *frame)
{
    clear_scene();
    if (!frame || frame->version != RD_BRIDGE_VERSION || frame->bytes != sizeof *frame ||
        !frame->epoch || frame->stride != sizeof(entity_t) || !frame->services ||
        frame->services->version != RD_BRIDGE_VERSION ||
        (frame->services->bytes != sizeof(rd_render_services) &&
         frame->services->bytes != sizeof(rd_render_lighting_services)))
        return 0;
    if (frame->count && (!frame->entities || !frame->bindings || !ensure_binding_capacity(frame->count)))
        return 0;
    scene_epoch = frame->epoch;
    scene_entities = (const entity_t *)frame->entities;
    scene_count = frame->count;
    if (frame->count)
        memcpy(scene_bindings, frame->bindings, (size_t)frame->count * sizeof *scene_bindings);
    memcpy(&services, frame->services, frame->services->bytes);
    services_valid = 1;
    return 1;
}

static int sample_mdx(const struct kp_ref_model_s *model_ptr, int frame_num, uint32_t capacity,
    float (*points)[4], rd_mdx_sample *out)
{
    const model_t *mod = (const model_t *)model_ptr;
    const rmodel_t *rm;
    const rm_frame_t *fr;
    const dtrivertx_t *v;
    int i, j;

    if (!mod || mod->type != mod_alias || !mod->rm || !mod->rm->raw_mdx || !points || !out)
        return 0;
    rm = mod->rm;
    if (frame_num < 0 || frame_num >= rm->num_frames || rm->num_poseverts <= 0 ||
        (uint32_t)rm->num_poseverts > capacity || !rm->frames || !rm->vframes)
        return 0;

    fr = &rm->frames[frame_num];
    v = rm->vframes + (size_t)frame_num * (size_t)rm->num_poseverts;
    for (i = 0; i < rm->num_poseverts; ++i) {
        for (j = 0; j < 3; ++j)
            points[i][j] = (float)v[i].v[j] * fr->scale[j] + fr->translate[j];
        points[i][3] = 0.0f;
    }

    out->name = mod->name;
    out->raw = rm->raw_mdx;
    out->bytes = rm->raw_mdx_bytes;
    out->vertices = (uint32_t)rm->num_poseverts;
    return 1;
}

static const rd_renderer_api renderer_api = {
    RD_BRIDGE_VERSION,
    sizeof renderer_api,
    clear_scene,
    bind_frame,
    sample_mdx
};

const rd_renderer_api *KP_RagdollRendererAPI(uint32_t version, uint32_t bytes)
{
    if (version != RD_BRIDGE_VERSION || bytes != sizeof renderer_api)
        return NULL;
    return &renderer_api;
}

int rd_renderer_binding(const void *entity_ptr, rd_scene_binding *out)
{
    const entity_t *e = (const entity_t *)entity_ptr;
    ptrdiff_t idx;

    if (!e || !out || !services_valid || !scene_epoch || !scene_count || !scene_entities ||
        scene_entities != r_newrefdef.entities || (uint32_t)r_newrefdef.num_entities != scene_count)
        return 0;
    idx = e - scene_entities;
    if (idx < 0 || (uint32_t)idx >= scene_count)
        return 0;
    *out = scene_bindings[(uint32_t)idx];
    return out->key.epoch == scene_epoch && rd_key_valid(&out->key);
}

void rd_renderer_begin_alias(void)
{
    light_entity = NULL;
    light_state = RD_LIGHT_ORIGIN_NONE;
    normals_entity = NULL;
}

int rd_renderer_world_bounds(const void *entity_ptr, float bounds[8][3])
{
    rd_scene_binding binding;
    if (!bounds || !services_valid || !services.base.Bounds || !rd_renderer_binding(entity_ptr, &binding))
        return 0;
    return services.base.Bounds(&binding, entity_ptr, bounds);
}

int rd_renderer_lighting_origin(const void *entity_ptr, float origin[3])
{
    rd_scene_binding binding;
    if (!entity_ptr || !origin)
        return RD_LIGHT_ORIGIN_NONE;
    if (light_entity == entity_ptr) {
        if (light_state != RD_LIGHT_ORIGIN_NONE)
            memcpy(origin, light_origin, sizeof light_origin);
        return light_state;
    }
    light_entity = entity_ptr;
    light_state = RD_LIGHT_ORIGIN_NONE;
    if (!services_valid || !services.LightingOrigin || !rd_renderer_binding(entity_ptr, &binding))
        return RD_LIGHT_ORIGIN_NONE;
    light_state = services.LightingOrigin(&binding, entity_ptr, light_origin);
    if (light_state == RD_LIGHT_ORIGIN_STOCK) {
        int j;
        for (j = 0; j < 3; ++j) {
            if (((const entity_t *)entity_ptr)->origin[j] != light_origin[j]) {
                light_state = RD_LIGHT_ORIGIN_MOVED;
                break;
            }
        }
    }
    if (light_state != RD_LIGHT_ORIGIN_NONE)
        memcpy(origin, light_origin, sizeof light_origin);
    return light_state;
}

int rd_renderer_capture_pending(const void *entity_ptr, const char *name)
{
    rd_scene_binding binding;
    if (!name || !services_valid || !services.base.CapturePending || !rd_renderer_binding(entity_ptr, &binding))
        return 0;
    return services.base.CapturePending(&binding, entity_ptr, name);
}

int rd_renderer_process_mesh(const void *entity_ptr, const char *name, const void *mdx,
    uint32_t bytes, uint32_t vertices, float (*points)[4])
{
    rd_scene_binding binding;
    if (!entity_ptr || !name || !mdx || !vertices || !points || !services_valid ||
        !services.base.Mesh || !rd_renderer_binding(entity_ptr, &binding))
        return 0;
    if (vertices > normals_capacity) {
        float (*grown)[3] = (float (*)[3])realloc(normals_scratch, (size_t)vertices * sizeof *grown);
        if (!grown)
            return 0;
        normals_scratch = grown;
        normals_capacity = vertices;
    }
    if (!services.base.Mesh(&binding, entity_ptr, name, mdx, bytes, vertices, points, normals_scratch))
        return 0;
    normals_entity = entity_ptr;
    return 1;
}

const float (*rd_renderer_normals(const void *entity_ptr))[3]
{
    return (entity_ptr && entity_ptr == normals_entity) ? (const float (*)[3])normals_scratch : NULL;
}

void rd_renderer_capture_culled_mdx(void *entity_ptr, const char *name, const void *rm_ptr, float backlerp)
{
    entity_t *e = (entity_t *)entity_ptr;
    const rmodel_t *rm = (const rmodel_t *)rm_ptr;
    const rm_frame_t *frame, *oldframe;
    const dtrivertx_t *v, *ov;
    float frontlerp, move[3], frontv[3], backv[3];
    int i, j;

    if (!e || !name || !rm || !rm->raw_mdx || rm->gltf || rm->skel || rm->num_poseverts <= 0 ||
        e->frame < 0 || e->frame >= rm->num_frames || e->oldframe < 0 || e->oldframe >= rm->num_frames ||
        !rm->frames || !rm->vframes)
        return;

    if ((uint32_t)rm->num_poseverts > culled_capacity) {
        float (*grown)[4] = (float (*)[4])realloc(culled_points, (size_t)rm->num_poseverts * sizeof *grown);
        if (!grown)
            return;
        culled_points = grown;
        culled_capacity = (uint32_t)rm->num_poseverts;
    }

    frame = &rm->frames[e->frame];
    oldframe = &rm->frames[e->oldframe];
    v = rm->vframes + (size_t)e->frame * (size_t)rm->num_poseverts;
    ov = rm->vframes + (size_t)e->oldframe * (size_t)rm->num_poseverts;

    {
        vec3_t delta, vectors[3];
        VectorSubtract(e->oldorigin, e->origin, delta);
        AngleVectors(e->angles, vectors[0], vectors[1], vectors[2]);
        move[0] = DotProduct(delta, vectors[0]);
        move[1] = -DotProduct(delta, vectors[1]);
        move[2] = DotProduct(delta, vectors[2]);
    }
    if (e->frame == e->oldframe || (e->renderfx2 & 8))
        backlerp = 0.0f;
    frontlerp = 1.0f - backlerp;

    for (j = 0; j < 3; ++j) {
        move[j] = backlerp * (move[j] + oldframe->translate[j]) + frontlerp * frame->translate[j];
        frontv[j] = frontlerp * frame->scale[j];
        backv[j] = backlerp * oldframe->scale[j];
    }

    for (i = 0; i < rm->num_poseverts; ++i) {
        for (j = 0; j < 3; ++j)
            culled_points[i][j] = move[j] + (float)ov[i].v[j] * backv[j] + (float)v[i].v[j] * frontv[j];
        culled_points[i][3] = 0.0f;
    }

    rd_renderer_process_mesh(e, name, rm->raw_mdx, rm->raw_mdx_bytes, (uint32_t)rm->num_poseverts, culled_points);
}
