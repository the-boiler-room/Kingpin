/* Included by the checked SDK G_SAVE.C overlay, after its field tables.
 * These are retail-format validation and relocation helpers, not retail code.
 */
#include "retail_save_bindings.h"
#include "retail_save_map.h"

#ifdef KPX_GAME_API_H
#define KP_SAVE_RETAIL_CLIENT_BYTES KP_RETAIL_GCLIENT_SIZE
#define KP_SAVE_GCLIENT_LAYOUT_OK (offsetof(gclient_t, kpx_pmove) == 4816)
#define KP_SAVE_IS_KPX_LEVEL() (kpx_active ? 1 : 0)
#define KP_SAVE_MAX_ENT_CAP() KPX_DEFAULT_MAX_EDICTS
#else
#define KP_SAVE_RETAIL_CLIENT_BYTES sizeof(gclient_t)
#define KP_SAVE_GCLIENT_LAYOUT_OK (sizeof(gclient_t) == 4816)
#define KP_SAVE_IS_KPX_LEVEL() 0
#define KP_SAVE_MAX_ENT_CAP() 2048
#endif

typedef char kp_save_layout_check[
    sizeof(game_locals_t) == 1564 && KP_SAVE_GCLIENT_LAYOUT_OK &&
    sizeof(edict_t) == 2428 && sizeof(level_locals_t) == 31916 &&
    sizeof(cast_memory_t) == 60 && sizeof(cast_group_t) == 8 &&
    F_FUNCTION == KP_SAVE_FUNCTION && F_MMOVE == KP_SAVE_MOVEMENT ? 1 : -1];

typedef struct {
    FILE *file;
    long length;
    long at;
} kp_save_cursor;

static kp_save_binding_map kp_retail_map;
static int kp_retail_mode;
static int kp_write_retail_mode;

static int kp_save_cursor_open(kp_save_cursor *cursor, FILE *file)
{
    long size;
    if (fseek(file, 0, SEEK_END) || (size = ftell(file)) <= 0 ||
        fseek(file, 0, SEEK_SET))
        return 0;
    cursor->file = file;
    cursor->length = size;
    cursor->at = 0;
    return 1;
}

static int kp_save_take(kp_save_cursor *cursor, void *data, size_t size)
{
    if (size > (size_t)(cursor->length - cursor->at) ||
        fread(data, 1, size, cursor->file) != size)
        return 0;
    cursor->at += (long)size;
    return 1;
}

static int kp_save_record(kp_save_cursor *cursor, field_t *table,
                          size_t size, int clients, int entities)
{
    byte data[sizeof(level_locals_t)];
    field_t *field;
    int value, translated, limit;
    if (size > sizeof(data) || !kp_save_take(cursor, data, size))
        return 0;
    for (field = table; field->name; ++field) {
        if (field->flags & FFL_SPAWNTEMP)
            continue;
        switch (field->type) {
        case F_LSTRING: case F_EDICT: case F_CLIENT: case F_ITEM:
        case F_CAST_MEMORY: case F_FUNCTION: case F_MMOVE:
            if (field->ofs < 0 || (size_t)field->ofs + 4 > size)
                return 0;
            memcpy(&value, data + field->ofs, 4);
            break;
        case F_INT: case F_FLOAT: case F_ANGLEHACK: case F_VECTOR: case F_IGNORE:
            continue;
        default:
            return 0;
        }
        if (field->type == F_LSTRING) {
            int i, ch;
            if (value < 0 || value > cursor->length - cursor->at)
                return 0;
            for (i = 0; i < value; ++i) {
                ch = fgetc(cursor->file);
                if (ch == EOF || (ch == 0) != (i == value - 1))
                    return 0;
                ++cursor->at;
            }
        } else if (field->type == F_FUNCTION || field->type == F_MMOVE) {
            if (!KP_SaveTranslateOffset(&kp_retail_map, field->type, value, &translated))
                return 0;
        } else {
            limit = field->type == F_EDICT ? entities :
                    field->type == F_CLIENT ? clients :
                    field->type == F_ITEM ? 53 : 4096;
            if (value < -1 || value >= limit)
                return 0;
        }
    }
    return 1;
}

static int kp_save_records(kp_save_cursor *cursor, field_t *table,
                           size_t size, int limit, int clients, int entities)
{
    int index, previous = -1;
    while (kp_save_take(cursor, &index, sizeof(index))) {
        if (index == -1)
            return 1;
        if (index <= previous || index >= limit ||
            !kp_save_record(cursor, table, size, clients, entities))
            return 0;
        previous = index;
    }
    return 0;
}

static int kp_save_game_preflight(FILE *file)
{
    static const char retail[16] = "Sep  8 1999";
    static const char own[16] = KP_OWN_SAVE_DATE;
    kp_save_cursor cursor;
    game_locals_t saved;
    char date[16];
    int i;
    kp_retail_mode = 0;
    if (!kp_save_cursor_open(&cursor, file) || !kp_save_take(&cursor, date, 16))
        return 0;
    if (!memcmp(date, own, 16))
        return fseek(file, 0, SEEK_SET) == 0;
    if (memcmp(date, retail, 16) || !kp_save_take(&cursor, &saved, sizeof(saved)) ||
        saved.maxclients < 1 || saved.maxclients > 256 ||
        saved.maxentities <= saved.maxclients || saved.maxentities > 2048 ||
        saved.maxentities > game.maxentities || saved.maxclients != game.maxclients ||
        saved.num_items != 53 || (saved.autosaved != 0 && saved.autosaved != 1))
        return 0;
    for (i = 0; i < saved.maxclients; ++i)
        if (!kp_save_record(&cursor, clientfields, KP_SAVE_RETAIL_CLIENT_BYTES, saved.maxclients, saved.maxentities))
            return 0;
    if (cursor.at != cursor.length || fseek(file, 0, SEEK_SET) != 0)
        return 0;
    kp_retail_mode = 1;
    return 1;
}

static int kp_save_level_preflight(FILE *file)
{
    kp_save_cursor cursor;
    unsigned long anchor;
    int size;
    int retail_ent_limit;
    byte groups[16 * sizeof(cast_group_t)];
    kp_retail_mode = 0;
    if (!kp_save_cursor_open(&cursor, file) ||
        !kp_save_take(&cursor, &size, 4) || size != sizeof(edict_t) ||
        !kp_save_take(&cursor, &anchor, 4))
        return 0;
    if (anchor == (unsigned long)InitGame)
        return fseek(file, 0, SEEK_SET) == 0;
    retail_ent_limit = game.maxentities < 2048 ? game.maxentities : 2048;
    if (anchor != KP_RETAIL_SAVE_INIT || game.maxclients < 1 || game.maxclients > 256 ||
        game.maxentities <= game.maxclients || game.maxentities > KP_SAVE_MAX_ENT_CAP() ||
        !KP_SaveBindingsInit(&kp_retail_map, kp_retail_bindings,
                            sizeof(kp_retail_bindings) / sizeof(kp_retail_bindings[0])) ||
        !kp_save_take(&cursor, groups, sizeof(groups)) ||
        !kp_save_records(&cursor, castmemoryfields, sizeof(cast_memory_t), 4096, game.maxclients, retail_ent_limit) ||
        !kp_save_record(&cursor, levelfields, sizeof(level_locals_t), game.maxclients, retail_ent_limit) ||
        !kp_save_records(&cursor, fields, sizeof(edict_t), retail_ent_limit, game.maxclients, retail_ent_limit) ||
        cursor.at != cursor.length || fseek(file, 0, SEEK_SET))
        return 0;
    kp_retail_mode = 1;
    return 1;
}

static int kp_save_read_offset(int field_type, int value)
{
    int translated;
    if (!kp_retail_mode)
        return value;
    if (!KP_SaveTranslateOffset(&kp_retail_map, field_type, value, &translated)) {
        gi.error("Unsupported retail 1.21 saved pointer");
        return 0;
    }
    return translated;
}

static int kp_save_field_can_write_retail(field_t *table, const byte *base)
{
    field_t *field;
    for (field = table; field->name; ++field) {
        const byte *ptr;
        int cur_ofs, retail_ofs;
        if (field->flags & FFL_SPAWNTEMP)
            continue;
        if (field->type != F_FUNCTION && field->type != F_MMOVE)
            continue;
        memcpy(&ptr, base + field->ofs, sizeof(ptr));
        if (!ptr)
            continue;
        if (field->type == F_FUNCTION)
            cur_ofs = (int)(ptr - (const byte *)InitGame);
        else
            cur_ofs = (int)(ptr - (const byte *)&mmove_reloc);
        if (!KP_SaveTranslateToRetail(&kp_retail_map, field->type, cur_ofs, &retail_ofs)) {
            gi.dprintf("KPX retail save fallback: unmapped %s pointer (type=%d ofs=%d)\n",
                       field->name, field->type, cur_ofs);
            return 0;
        }
    }
    return 1;
}

static int kp_save_level_can_write_retail(void)
{
    int i, j;
    if (KP_SAVE_IS_KPX_LEVEL())
        return 0;
    if (globals.num_edicts > 2048 || game.maxclients < 1 || game.maxclients > 256)
        return 0;
    if (!KP_SaveBindingsInit(&kp_retail_map, kp_retail_bindings,
                             sizeof(kp_retail_bindings) / sizeof(kp_retail_bindings[0])))
        return 0;
    if (!kp_save_field_can_write_retail(levelfields, (const byte *)&level))
        return 0;
    if (g_cast_memory) {
        for (i = 0; i < MAX_CHARACTERS; ++i) {
            for (j = 0; j < MAX_CHARACTERS; ++j) {
                const cast_memory_t *cm = &g_cast_memory[i * MAX_CHARACTERS + j];
                if (!cm->cast_ent)
                    continue;
                if (!kp_save_field_can_write_retail(castmemoryfields, (const byte *)cm))
                    return 0;
            }
        }
    }
    if (g_edicts) {
        for (i = 0; i < globals.num_edicts; ++i) {
            if (!g_edicts[i].inuse)
                continue;
            if (!kp_save_field_can_write_retail(fields, (const byte *)&g_edicts[i]))
                return 0;
        }
    }
    return 1;
}

static int kp_save_game_can_write_retail(void)
{
    int i;
    if (KP_SAVE_IS_KPX_LEVEL())
        return 0;
    if (globals.num_edicts > 2048 || game.maxclients < 1 || game.maxclients > 256)
        return 0;
    if (!KP_SaveBindingsInit(&kp_retail_map, kp_retail_bindings,
                             sizeof(kp_retail_bindings) / sizeof(kp_retail_bindings[0])))
        return 0;
    if (game.clients) {
        for (i = 0; i < game.maxclients; ++i) {
            if (!kp_save_field_can_write_retail(clientfields, (const byte *)&game.clients[i]))
                return 0;
        }
    }
    return 1;
}

static int kp_save_write_offset(int field_type, int value)
{
    int retail_ofs;
    if (!kp_write_retail_mode)
        return value;
    if (!KP_SaveTranslateToRetail(&kp_retail_map, field_type, value, &retail_ofs)) {
        gi.error("KPX retail save writer: unmapped pointer");
        return 0;
    }
    return retail_ofs;
}
