#ifndef KP_RETAIL_SAVE_BINDINGS_H
#define KP_RETAIL_SAVE_BINDINGS_H

#include <stddef.h>

/* SDK G_SAVE.C serializes these two field types relative to distinct anchors. */
enum {
    KP_SAVE_FUNCTION = 9,
    KP_SAVE_MOVEMENT = 10,
    KP_SAVE_BINDING_LIMIT = 65536
};

typedef struct {
    int field_type;
    int retail_offset;
    int current_offset;
} kp_save_binding;

typedef struct {
    const kp_save_binding *bindings;
    size_t count;
} kp_save_binding_map;

/* The caller supplies immutable, build-verified metadata, sorted by type/offset.
 * This layer never forms or calls a pointer. It does not authorize a save's
 * writer, layout, record bounds, or otherwise unverified target identities.
 */
int KP_SaveBindingsInit(kp_save_binding_map *map,
                        const kp_save_binding *bindings, size_t count);
int KP_SaveTranslateOffset(const kp_save_binding_map *map, int field_type,
                           int retail_offset, int *current_offset);
int KP_SaveTranslateToRetail(const kp_save_binding_map *map, int field_type,
                             int current_offset, int *retail_offset);

#endif
