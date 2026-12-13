/* Offline unit tests for src/game_compat/retail_save_bindings.c */

#include <stdio.h>
#include <stdlib.h>
#include "retail_save_bindings.h"

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        return 1; \
    } \
} while (0)

int main(void)
{
    static const kp_save_binding valid_rows[] = {
        { KP_SAVE_FUNCTION, -500, 100 },
        { KP_SAVE_FUNCTION, -100, 200 },
        { KP_SAVE_FUNCTION,    1, 300 },
        { KP_SAVE_FUNCTION,  450, 400 },
        { KP_SAVE_MOVEMENT, -320, 500 },
        { KP_SAVE_MOVEMENT,   42, 600 },
        { KP_SAVE_MOVEMENT,  999, 700 },
    };
    static const kp_save_binding bad_type[] = {
        { 8, 10, 20 },
    };
    static const kp_save_binding bad_type_hi[] = {
        { 11, 10, 20 },
    };
    static const kp_save_binding zero_retail[] = {
        { KP_SAVE_FUNCTION, 0, 20 },
    };
    static const kp_save_binding zero_cur[] = {
        { KP_SAVE_FUNCTION, 10, 0 },
    };
    static const kp_save_binding unsorted_type[] = {
        { KP_SAVE_MOVEMENT, 10, 20 },
        { KP_SAVE_FUNCTION, 20, 30 },
    };
    static const kp_save_binding unsorted_ofs[] = {
        { KP_SAVE_FUNCTION, 50, 20 },
        { KP_SAVE_FUNCTION, 10, 30 },
    };
    static const kp_save_binding dup_entry[] = {
        { KP_SAVE_MOVEMENT, 42, 100 },
        { KP_SAVE_MOVEMENT, 42, 200 },
    };

    kp_save_binding_map map;
    int out = -1;

    /* Invalid translate before init */
    map.bindings = NULL;
    map.count = 0;
    CHECK(!KP_SaveTranslateOffset(NULL, KP_SAVE_FUNCTION, 0, &out), "NULL map must fail");
    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, 0, &out), "uninitialized map must fail");

    /* Invalid init arguments */
    CHECK(!KP_SaveBindingsInit(NULL, valid_rows, 1), "NULL map init must fail");
    CHECK(!KP_SaveBindingsInit(&map, NULL, 1), "NULL bindings init must fail");
    CHECK(!KP_SaveBindingsInit(&map, valid_rows, 0), "empty count must fail");
    CHECK(!KP_SaveBindingsInit(&map, valid_rows, KP_SAVE_BINDING_LIMIT + 1), "over-limit count must fail");
    CHECK(!KP_SaveBindingsInit(&map, bad_type, 1), "invalid field_type 8 must fail");
    CHECK(!KP_SaveBindingsInit(&map, bad_type_hi, 1), "invalid field_type 11 must fail");
    CHECK(!KP_SaveBindingsInit(&map, zero_retail, 1), "zero retail_offset must fail");
    CHECK(!KP_SaveBindingsInit(&map, zero_cur, 1), "zero current_offset must fail");
    CHECK(!KP_SaveBindingsInit(&map, unsorted_type, 2), "unsorted field_type must fail");
    CHECK(!KP_SaveBindingsInit(&map, unsorted_ofs, 2), "unsorted retail_offset must fail");
    CHECK(!KP_SaveBindingsInit(&map, dup_entry, 2), "duplicate entry must fail");
    CHECK(map.bindings == NULL && map.count == 0, "failed init must clear map");

    /* Valid init and lookups */
    CHECK(KP_SaveBindingsInit(&map, valid_rows, sizeof(valid_rows) / sizeof(valid_rows[0])),
          "valid sorted table init must succeed");

    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, 0, NULL), "NULL out ptr must fail");
    CHECK(!KP_SaveTranslateOffset(&map, 0, 0, &out), "invalid type 0 must fail");
    CHECK(!KP_SaveTranslateOffset(&map, 8, -500, &out), "invalid type 8 must fail");

    out = 9999;
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, 0, &out) && out == 0,
          "zero function offset must map to 0");
    out = 9999;
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_MOVEMENT, 0, &out) && out == 0,
          "zero movement offset must map to 0");

    /* Exact binary search boundary/middle hits */
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, -500, &out) && out == 100, "func first");
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, -100, &out) && out == 200, "func second");
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION,    1, &out) && out == 300, "func third");
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION,  450, &out) && out == 400, "func last");

    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_MOVEMENT, -320, &out) && out == 500, "mmove first");
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_MOVEMENT,   42, &out) && out == 600, "mmove mid");
    CHECK(KP_SaveTranslateOffset(&map, KP_SAVE_MOVEMENT,  999, &out) && out == 700, "mmove last");

    /* Misses and cross-type isolation */
    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, -501, &out), "below range miss");
    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, 2, &out), "gap miss");
    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, 42, &out), "mmove offset queried as func must miss");
    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_MOVEMENT, -500, &out), "func offset queried as mmove must miss");
    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_MOVEMENT, 1000, &out), "above range miss");

    /* Reverse translation (current -> retail) for writing 1999-compatible saves */
    CHECK(!KP_SaveTranslateToRetail(NULL, KP_SAVE_FUNCTION, 0, &out), "reverse NULL map must fail");
    CHECK(!KP_SaveTranslateToRetail(&map, KP_SAVE_FUNCTION, 0, NULL), "reverse NULL out must fail");
    CHECK(!KP_SaveTranslateToRetail(&map, 8, 100, &out), "reverse invalid type must fail");
    out = 9999;
    CHECK(KP_SaveTranslateToRetail(&map, KP_SAVE_FUNCTION, 0, &out) && out == 0, "reverse zero func -> 0");
    out = 9999;
    CHECK(KP_SaveTranslateToRetail(&map, KP_SAVE_MOVEMENT, 0, &out) && out == 0, "reverse zero mmove -> 0");
    CHECK(KP_SaveTranslateToRetail(&map, KP_SAVE_FUNCTION, 100, &out) && out == -500, "reverse func first");
    CHECK(KP_SaveTranslateToRetail(&map, KP_SAVE_FUNCTION, 400, &out) && out == 450, "reverse func last");
    CHECK(KP_SaveTranslateToRetail(&map, KP_SAVE_MOVEMENT, 500, &out) && out == -320, "reverse mmove first");
    CHECK(KP_SaveTranslateToRetail(&map, KP_SAVE_MOVEMENT, 700, &out) && out == 999, "reverse mmove last");
    CHECK(!KP_SaveTranslateToRetail(&map, KP_SAVE_FUNCTION, 500, &out), "reverse cross-type isolation");
    CHECK(!KP_SaveTranslateToRetail(&map, KP_SAVE_MOVEMENT, 12345, &out), "reverse miss");

    /* Re-init failure resets map */
    CHECK(!KP_SaveBindingsInit(&map, dup_entry, 2), "failed re-init must reject");
    CHECK(!KP_SaveTranslateOffset(&map, KP_SAVE_FUNCTION, -500, &out), "failed re-init must clear map");

    printf("retailsave_test: all assertions passed\n");
    return 0;
}
