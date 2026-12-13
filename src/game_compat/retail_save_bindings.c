#include "retail_save_bindings.h"

/* The original PC save format stores signed 32-bit relative pointer offsets. */
typedef char kp_save_requires_32_bit_int[sizeof(int) == 4 ? 1 : -1];

static int valid_type(int field_type)
{
    return field_type == KP_SAVE_FUNCTION || field_type == KP_SAVE_MOVEMENT;
}

int KP_SaveBindingsInit(kp_save_binding_map *map,
                        const kp_save_binding *bindings, size_t count)
{
    size_t i;

    if (!map)
        return 0;
    map->bindings = NULL;
    map->count = 0;
    if (!bindings || !count || count > KP_SAVE_BINDING_LIMIT)
        return 0;

    for (i = 0; i < count; ++i) {
        const kp_save_binding *row = &bindings[i];
        if (!valid_type(row->field_type) || !row->retail_offset ||
            !row->current_offset)
            return 0;
        if (i && (bindings[i - 1].field_type > row->field_type ||
            (bindings[i - 1].field_type == row->field_type &&
             bindings[i - 1].retail_offset >= row->retail_offset)))
            return 0;
    }
    map->bindings = bindings;
    map->count = count;
    return 1;
}

int KP_SaveTranslateOffset(const kp_save_binding_map *map, int field_type,
                           int retail_offset, int *current_offset)
{
    size_t first = 0, last;

    if (!map || !map->bindings || !map->count ||
        map->count > KP_SAVE_BINDING_LIMIT || !valid_type(field_type) ||
        !current_offset)
        return 0;
    if (!retail_offset) {
        *current_offset = 0;
        return 1;
    }

    last = map->count;
    while (first < last) {
        size_t middle = first + (last - first) / 2;
        const kp_save_binding *row = &map->bindings[middle];
        if (row->field_type < field_type ||
            (row->field_type == field_type && row->retail_offset < retail_offset))
            first = middle + 1;
        else
            last = middle;
    }
    if (first == map->count || map->bindings[first].field_type != field_type ||
        map->bindings[first].retail_offset != retail_offset)
        return 0;
    *current_offset = map->bindings[first].current_offset;
    return 1;
}

int KP_SaveTranslateToRetail(const kp_save_binding_map *map, int field_type,
                             int current_offset, int *retail_offset)
{
    size_t i;

    if (!map || !map->bindings || !map->count ||
        map->count > KP_SAVE_BINDING_LIMIT || !valid_type(field_type) ||
        !retail_offset)
        return 0;
    if (!current_offset) {
        *retail_offset = 0;
        return 1;
    }

    for (i = 0; i < map->count; ++i) {
        const kp_save_binding *row = &map->bindings[i];
        if (row->field_type == field_type && row->current_offset == current_offset) {
            *retail_offset = row->retail_offset;
            return 1;
        }
    }
    return 0;
}
