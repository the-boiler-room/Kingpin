#ifndef KP_RETAIL_FLAME_FRAMES_H
#define KP_RETAIL_FLAME_FRAMES_H

/* Retail's flamethrower scan reads these eleven words. The SDK's eight-word
 * initializer has no terminator and depends on the following data. Retain the
 * repeated 6 and the frame-16 match observed in retail, rather than adding a
 * zero immediately after 13. See retail-projectile-source-group-20261121.json.
 */
#define KP_RETAIL_FLAME_FIRE_FRAMES {6, 7, 8, 9, 10, 11, 12, 13, 6, 16, 0}

#endif
