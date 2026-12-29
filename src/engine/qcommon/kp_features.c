/*
 * kp_features.c: Shared declarative feature registry, presets, and profile I/O.
 * Standalone C89/C99 compatible: shared by kingpin.exe, kp_launcher.exe, and feat_test.exe.
 */
#include "kp_features.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#define _snprintf snprintf
#endif

#define PM_VANILLA  (1u << KP_PRESET_VANILLA)
#define PM_MODERN   (1u << KP_PRESET_MODERN_ONLINE)
#define PM_EXTFULL  (1u << KP_PRESET_EXT_FULL)

#define PM_ALL_MOD  (PM_MODERN | PM_EXTFULL)
#define PM_EXT_ANY  (PM_EXTFULL)

#define COMPAT_ALL  (KP_COMPAT_STOCK_NET | KP_COMPAT_STOCK_SAVES | KP_COMPAT_STOCK_GAMEDLL)
#define COMPAT_SP   (KP_COMPAT_STOCK_SAVES | KP_COMPAT_STOCK_GAMEDLL)

static const kp_feature_t kp_feature_table[] = {
    /* Graphics & Rendering */
    {
        "r_post", "Post-Processing Pipeline (Auto-Bypass)", "Graphics",
        "Enables the post-processing pipeline automatically when an effect such as bloom needs it (0.00 ms bypass when unused).",
        "Steve Carratt / Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_bloom", "Bloom & Post-Frame Glow", "Graphics",
        "Adds soft glow around bright lights, muzzle flashes, and emissive surfaces.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "gl_anisotropy", "Anisotropic Texture Filtering (1=Off, 2..16)", "Graphics",
        "Sharpens oblique floor and wall textures using anisotropic filtering (1 = retail/patched off, 16 = Full KPX max).",
        "Steve Carratt / Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_VID, COMPAT_ALL,
        "1", "16", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "16", 1.0f, 16.0f, 1.0f
    },
    {
        "gl_shadows", "Entity Shadows (0=Off, 1=Retail, 2=Enhanced)", "Graphics",
        "Controls dynamic model shadows: 0 = off (retail/patched default), 1 = retail shadow, 2 = enhanced ground-projected shadow.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "2", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "2", 0.0f, 2.0f, 1.0f
    },
    {
        "gl_shadowstyle", "Blended Height-Fading Shadows (Community Patch)", "Graphics",
        "Uses Community Patch translucent height-fading shadows instead of opaque 1999 Kingpin 1.21 shadows when gl_shadows is active.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_directional_lighting", "Model Directional Lighting Ambient Floor", "Graphics",
        "Sets r_directional_lighting to 2 (Community Patch ambient floor) instead of 1 (1999 retail 1.21 directional lighting).",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "1", "2", PM_ALL_MOD, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_dewobble", "MD2/MDX Vertex Position Dewobble", "Graphics",
        "Smooths quantized 8-bit MD2/MDX vertex wobble and averages seam normals when models load.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_alphalightmaps", "Lightmaps on Masked & Translucent Brushes", "Graphics",
        "Applies BSP lightmap illumination to masked alpha-test and translucent brush entities.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_picblend", "Alpha-Blended 2D HUD Pictures", "Graphics",
        "Uses smooth alpha blending for 2D HUD pictures instead of hard 1999 alpha-test edges.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_lightkeephue", "Preserve Model Lighting Hue", "Graphics",
        "Preserves saturated colored lighting hues on models instead of clamping channels to white.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_glowpulse", "Pulsing RF_GLOW Entity Lighting", "Graphics",
        "Adds smooth pulsing brightness to glowing pickups and RF_GLOW entities.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_gunflashlight", "First-Person Weapon Flashlight Illumination", "Graphics",
        "Allows dynamic lights and flashlights to illuminate the first-person weapon model.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_worldfast", "Chunked Static World Renderer", "Graphics",
        "Batches static BSP world surfaces into GPU chunks for faster rendering on modern GPUs.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_worldtexarray", "World Diffuse & Lightmap Texture Arrays", "Graphics",
        "Packs world diffuse and lightmap textures into 2D texture arrays to minimize draw-call binds.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "r_worldfast", NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_hires", "Hi-Res Texture & Model Overrides", "Graphics",
        "Loads replacement images and models from the hires/ overlay folder.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_VID, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "r_async", "Background Texture Decoding", "Graphics",
        "Decodes non-HUD TGA/PNG/JPEG textures on a persistent background worker thread during gameplay to eliminate hitches.",
        "Steve Carratt / Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_finelightmaps", "BSPX Fine Lightmaps (DECOUPLED_LM)", "Graphics",
        "Uses higher-resolution per-face lightmaps embedded by modern compilers (ericw-tools DECOUPLED_LM) when present in a map.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_gltf", "glTF 2.0 Replacement Models", "Graphics",
        "Allows .glb and .gltf skeletal/PBR models to replace legacy .md2/.mdx models.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "r_md3", "MD3 Replacement Models", "Graphics",
        "Allows .md3 models to replace legacy .md2/.mdx models.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "r_pbr", "PBR Metallic-Roughness Shading", "Graphics",
        "Uses normal, occlusion, and metallic-roughness maps on glTF materials with shading=pbr.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "r_gltf", NULL
    },
    {
        "r_overlay", "Map Visual Overlays (.overlay.glb)", "Graphics",
        "Draws high-detail Blender map overlays on top of the unchanged BSP collision world.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "r_overlay_relief", "Overlay Normal-Map Relief", "Graphics",
        "Redistributes lightmap illumination using normal maps on opaque overlay materials.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "r_overlay", NULL
    },
    {
        "r_overlay_detail", "Overlay Detail Maps", "Graphics",
        "Blends close-up surface detail textures onto map overlay materials.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "r_overlay", NULL
    },
    {
        "r_world_normals", "BSP World Normal Maps & Water Ripples", "Graphics",
        "Enables tangent-space normal-map relief, lighting highlights, and animated water ripples declared in world texture .props files.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "gl_pow2", "Legacy 1999 Power-of-Two Texture Rescale", "Graphics",
        "Forces all textures to be rescaled to powers of two as in 1999 retail Kingpin.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_VID, COMPAT_ALL,
        "0", "1", PM_VANILLA, NULL, NULL
    },
    {
        "cl_adjustfov", "Widescreen Hor+ FOV Scaling", "Graphics",
        "Automatically widens horizontal FOV on widescreen monitors instead of cropping.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "cl_gunanyfov", "Independent View-Weapon FOV", "Graphics",
        "Keeps the first-person weapon in its own projection at high FOV values.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "cl_casings", "First-Person Shell Casing Ejection", "Graphics",
        "Spawns physics-bouncing brass shell casings from .eject weapon descriptors.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "cl_ragdoll", "Client-Side Ragdoll Corpse Physics", "Graphics",
        "Simulates articulated ragdoll corpses and bullet/explosion physics locally on the client.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "cl_ragdoll_nogib", "Prefer Whole-Body Ragdolls Over Gibbing", "Graphics",
        "Keeps killed ragdoll bodies intact on heavy hits instead of immediately exploding into gibs.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "cl_ragdoll", NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_flashlight_smooth", "Smooth High-FPS Flashlight", "Graphics",
        "Interpolates the player flashlight beam every frame instead of stepping at low tick rate.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "cl_flashlight_model", "First-Person Handheld Flashlight Model", "Graphics",
        "Draws a handheld first-person flashlight model in the lower-left view when the smooth or projected flashlight is active.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "r_flashlight_projected", "Projected Spotlight Flashlight", "Graphics",
        "Projects a real-time Doom 3-style spotlight beam across all surfaces inside the cone instead of a single aimed dot.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "r_flashlight_shadows", "Dynamic Flashlight Shadows", "Graphics",
        "Casts real-time dynamic shadows from world geometry, brush entities, alpha fences, and models inside projected flashlight beams.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "r_flashlight_projected", NULL
    },
    {
        "r_flashlight_volumetric", "Projected Flashlight Volumetric Cone", "Graphics",
        "Renders a soft volumetric dust/light cone around projected flashlight beams.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "r_flashlight_projected", NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_mp_hands", "Matching Multiplayer First-Person Hands", "Graphics",
        "Matches your first-person weapon arm and hand skin to your selected multiplayer/coop character model (always stock in singleplayer).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "cl_reload_anim", "3rd-Person Upper-Body Reload Animations", "Graphics",
        "Plays upper-body reload animations on other players without interrupting their leg movement or causing foot sliding.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "r_painskins_fallback", "Dynamic Pain-Skin Overlay Fallback", "Graphics",
        "Composites KPPainSkin blood overlays onto player and actor skins (including Crash Squad, Crenshaw Mafia, VIP, and custom skins) that do not ship native pain textures, while strictly obeying the Pain Skins slider.",
        "AliasConradColdwood / Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* HUD & UI */
    {
        "r_hires_font", "Hi-Res Crisp Console & Scoreboard Font", "HUD & UI",
        "Uses the crisp high-resolution scoreboard glyph sheet for console, HUD, and chat text.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_hitconfirm_hud", "Crosshair Hit-Confirm Flash", "HUD & UI",
        "Flashes a subtle crosshair tick when a KPX Wave 2 server confirms your shot landed.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_hurt_indicator", "Directional Hurt Indicator", "HUD & UI",
        "Shows a red screen-edge gradient indicating the direction of the last incoming hit.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "cl_kill_highlight", "Pinned Personal Kill & Death Highlights", "HUD & UI",
        "Highlights your own kills (yellow) and deaths (pink) in rounded pills pinned at the top of the kill feed.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_kill_teamcolor", "Team-Colored Names in Kill Feed", "HUD & UI",
        "Colors player names by their team in teamplay death messages (skipped for death messages involving you).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_kill_stats", "Inline Killer Health & Armor in Kill Feed", "HUD & UI",
        "Shows your killer's remaining health and light/heavy armor inline with icons on the death message instead of a separate line.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_server_feed", "Separate Server Message Feed Above Chat", "HUD & UI",
        "Moves non-death server messages (pickups, Bagman safe events, joins/leaves, notices) to a team-colored feed above chat to keep the kill feed clean.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_bot_icon", "Bot Robot Icon for '+' Bot Names", "HUD & UI",
        "Replaces the leading '+' next to bot player names with a robot icon across scoreboards, kill feed, chat, server feed, target ID, and banners.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_chat_glow", "Chat Text Dark Outer Glow", "HUD & UI",
        "Adds a subtle dark outer glow behind in-game chat text so messages stay legible over bright skies and walls.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_vote_menu", "On-Demand F4 Voting Menu & HUD", "HUD & UI",
        "Enables the mouse/keyboard F4 voting menu (maps, server moves, kicks, restart) and slide-in F1/F2/F3 vote HUD.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },

    /* Audio */
    {
        "ogg_enable", "OGG Music Playback Without CD", "Audio",
        "Plays soundtrack tracks from music/TrackNN.ogg or music/NN.ogg instead of requiring a CD.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "s_reverb", "Audio Reverb Mode (0=Off, 1=Retail 1.21, 2=Room)", "Audio",
        "Controls acoustic reverb: 0 = off, 1 = retail 1999 echoes, 2 = Community Patch room reverb.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "1", "2", PM_ALL_MOD, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "2", 0.0f, 2.0f, 1.0f
    },
    {
        "s_models", "Custom Model Sounds (Community Patch)", "Audio",
        "Allows custom player/model sound overrides as in the Community Patch.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_SND, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "s_async", "Background Async Sound Loader (Community Patch)", "Audio",
        "Loads sound files on a background thread to reduce mid-match hitches.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_SND, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_hitconfirm_sound", "Hit-Confirm Audio Tick", "Audio",
        "Plays an optional short audio tick when a KPX Wave 2 server confirms your shot landed (default OFF).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "s_sets", "Sound Sets & Animation Sound Events", "Audio",
        "Enables layered .wav.props sound sets and animation-frame sound triggers.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_SND, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "s_spatial_eq", "Spatial Audio EQ & Wall Occlusion", "Audio",
        "Applies distance air-absorption and smooth wall/underwater low-pass filtering to positional sounds.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "s_doppler", "Doppler Pitch Shift", "Audio",
        "Applies velocity-based Doppler pitch shifting to moving positional sounds and the listener.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "s_jump_timing", "Instant Jump Sound Timing", "Audio",
        "Trims leading wind-up silence from player jump sounds and plays your own jump audio immediately on takeoff without double-playing the server echo.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* Network & Timing */
    {
        "cl_async", "Uncoupled Render & Network Frame Rates", "Network",
        "Renders at r_maxfps independently while sending network commands at cl_maxfps.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "net_compress", "kpded2 Compressed Packets & Fast Downloads", "Network",
        "Announces cmp=1 to kpded2 servers for DEFLATE packets and chunked downloads.",
        "Monkey Harris / Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "sys_precisetiming", "High-Precision Frame Pacing", "Network",
        "Uses QueryPerformanceCounter instead of coarse 1 ms multimedia timers.",
        "Steve Carratt",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "cl_interp_auto", "Adaptive Snapshot Interp Smoothing", "Network",
        "Automatically tunes render interpolation delay between 1x and 2x snapshot intervals based on live arrival jitter and packet loss.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "kp_client_kpx_opts", "Accept Remote KPX Server Options & Extensions", "Network",
        "Allows remote KPX servers to enable synced gameplay options, modstack, voting, and KPX userinfo keys (OFF in Vanilla/Patched, preserved in Custom).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_kpxnet", "KPX Wave 2 Negotiated Netcode Extensions", "Network",
        "Negotiates Wave 2 kpxded2 netcode extensions (64-slot delta ring, bundled moves, Zstd snapshots, event redundancy, hit confirm).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_interp_ring", "Entity Interpolation History Ring", "Network",
        "Uses a 4-slot timestamped entity history ring with teleport reset guards for smoother remote player movement.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_pred_movers", "Client-Side Moving Door & Lift Prediction", "Network",
        "Predicts SOLID_BSP moving doors, lifts, trains, and rotating platforms locally between snapshots (enhanced automatically on kpxded2).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_pred_crouch", "Client-Side Crouch Prediction", "Network",
        "Predicts crouching and standing eye height immediately on all servers with smooth transitions while preserving walk bob and landing dips.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_autoreconnect", "Automatic Reconnect on Server Timeout", "Network",
        "Automatically retries reconnecting when a server restarts or times out transiently.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_httpdl", "Native HTTP/HTTPS FastDL Downloads", "Network",
        "Downloads maps and assets over HTTP/HTTPS when advertised by a KPX server, with automatic UDP fallback.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* Extended Limits (KPX) */
    {
        "kp_extlimits_world", "Extended Maps & Graphics", "Extended Limits",
        "Unlocks QBSP v38 huge geometry/leaffaces, >65K-vert models, large lightmaps, and dynamic textures. Safe with existing mods.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_STARTUP, COMPAT_SP,
        "0", "1", PM_EXT_ANY, NULL, NULL
    },
    {
        "kp_extlimits_game", "Extended Worlds, Entities & Multiplayer (Full KPX)", "Extended Limits",
        "Unlocks +/-268M world coords (29.3 fixed-point), 65K+ edicts/assets, fragmented packets, and KPX ABI v4. Automatically falls back to standard mode on legacy servers, classic mods, and standard maps.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_STARTUP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "kp_extlimits_world", NULL
    },
    {
        "kp_zfar", "Extended Draw Distance (32768)", "Extended Limits",
        "Raises the world far clipping plane from 4096 to 32768 units for huge vistas.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "4096", "32768", PM_EXT_ANY, "kp_extlimits_world", NULL
    },

    /* Gameplay */
    {
        "g_weapon_cancel", "Reload & Weapon-Ready Animation Cancel", "Gameplay",
        "Allows switching away to cancel reloads (keeping pre-reload clip ammo) and weapon-readying animations, while preserving post-fire recoil locks.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "dm_lightramp", "Multiplayer Dynamic Lightramps (target_lightramp)", "Gameplay",
        "Enables target_lightramp entities (including custom multi-step sequences and looping toggles) in multiplayer maps.",
        "Monkey Harris / Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "dm_cast_bum", "Multiplayer Sitting Bums (cast_bum_sit)", "Gameplay",
        "Allows cast_bum_sit, cast_buma, and cast_bumb map entities to spawn in multiplayer maps (matches Monkey Mod v2.1 beta).",
        "Monkey Harris / Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "dm_jumppad_lock", "Multiplayer Locked-Trajectory Jump Pads", "Gameplay",
        "Supports trigger_push spawnflag 2 jump pads that lock mid-air steering and damage knockback until landing (as used in team_terra_firma_b13 and Monkey Mod v2.1).",
        "Monkey Harris / Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "dm_props", "Multiplayer Map Props & Destructibles", "Gameplay",
        "Spawns props_* decorative/destructible models, func_explosive glass/brushes, and weather clouds in multiplayer maps when the props cvar is enabled.",
        "Monkey Harris / Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "dm_modern_entities", "Modern Community MP Map Entities & Fixes", "Gameplay",
        "Enables misc_model, target_timer stopwatches, team-filtered trigger_hurt, trigger_hurt_electric obituaries, and Monkey Mod spawnpoint/map compatibility fixes.",
        "Monkey Harris / Hypov8 / Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "dm_cast", "Multiplayer Full Cast & AI Spawning", "Gameplay",
        "Allows all cast_* character entities and ai_* helper entities to spawn and operate in multiplayer maps.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* KPX Server */
    {
        "sv_allow_vote", "KPX Server Voting (F4 & Console)", "KPX Server",
        "Allows players on a hosted KPX server to call and cast votes via F4 or console commands (votemap, voteserver, yes/no).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "sv_allow_vote_server", "KPX Server Vote-to-Move-Server", "KPX Server",
        "Allows players on a hosted KPX server to vote on moving everyone to another public server.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, "sv_allow_vote", NULL
    },
    {
        "sv_kpx_advertise", "KPX Upgrade Notice for Legacy Clients", "KPX Server",
        "Sends a one-time notice to non-KPX clients joining a multiplayer KPX server with the KPX download link.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },
    {
        "sv_kpx_force", "Force KPX-Only Protocol on All Maps", "KPX Server",
        "Requires KPX clients even on standard maps (off by default so standard maps stay open to legacy clients).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, 0u,
        "0", "1", 0u, "kp_extlimits_game", NULL
    },
    {
        "sv_require_kpx", "Require Full KPX Clients", "KPX Server",
        "Rejects non-Full-KPX clients (1999, Community Patch, and Vanilla/Patched presets) at connect time without forcing Protocol 33, so standard Protocol 32 mods like Crash and Monkey Mod keep working.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_autorecord", "Client Auto-Record Demos", "Demos",
        "Automatically records a timestamped client demo on each map load. 0 = off, >0 = max demos to keep, -1 = unlimited (no cap).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "20", 0u, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "0", -1.0f, 500.0f, 5.0f
    },
    {
        "sv_autorecord", "Server Auto-Record Demos", "KPX Server",
        "Automatically starts a server-side demo recording (serverrecord) on each multiplayer map load. 0 = off, >0 = max demos to keep, -1 = unlimited (no cap).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "50", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "50", -1.0f, 500.0f, 10.0f
    },

    /* Dedicated Server (kpded2) */
    {
        "sv_compress", "kpded2 Compressed Gamestate Packets", "kpded2 Server",
        "Compresses outgoing server snapshots for cmp=1 clients.",
        "Monkey Harris / R1CH",
        KP_SCOPE_KPDED2, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "sv_compress_downloads", "kpded2 Compressed File Downloads", "kpded2 Server",
        "Sends DEFLATE-compressed map/asset downloads to cmp=1 clients.",
        "Monkey Harris",
        KP_SCOPE_KPDED2, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "sv_antilag", "kpded2 Server Anti-Lag", "kpded2 Server",
        "Compensates instant-hit weapons for client ping (up to 500 ms).",
        "Monkey Harris",
        KP_SCOPE_KPDED2, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "sv_antiwallhack", "kpded2 Anti-Wallhack Culling", "kpded2 Server",
        "Withholds non-visible player entities from clients to block wallhacks.",
        "Monkey Harris",
        KP_SCOPE_KPDED2, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "sv_autoidle", "kpded2 Idle Mode When Empty", "kpded2 Server",
        "Reduces dedicated server CPU usage to near 0% while no players are connected.",
        "Monkey Harris",
        KP_SCOPE_KPDED2, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "allow_download_paks", "kpded2 Allow PAK Downloads", "kpded2 Server",
        "Permits clients to auto-download .pak archives from the server.",
        "Monkey Harris",
        KP_SCOPE_KPDED2, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "allow_download_pics", "kpded2 Allow HUD/Vote Pic Downloads", "kpded2 Server",
        "Permits clients to auto-download files in pics/ (team icons, map vote previews).",
        "Monkey Harris",
        KP_SCOPE_KPDED2, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "sv_plugins_autoload", "kpded2 Auto-Load Mod Server Plugins", "kpded2 Server",
        "Automatically loads sv_plugin.dll from stacked mod directories in kp_packdirs order.",
        "Joyeuse",
        KP_SCOPE_KPDED2, KP_APPLY_STARTUP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL
    },

    /* Monkey Mod (mmod) */
    {
        "antilag", "Monkey Mod Anti-Lag", "Monkey Mod",
        "Enables Unlagged-style hitscan compensation inside Monkey Mod.",
        "Monkey Harris",
        KP_SCOPE_MMOD, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_ALL_MOD, NULL, NULL
    },
    {
        "props", "Monkey Mod Map Props (Including Rats/Fish)", "Monkey Mod",
        "Controls Monkey Mod interactive map props (0=off, 2=all including ambient).",
        "Monkey Harris",
        KP_SCOPE_MMOD, KP_APPLY_MAP, COMPAT_ALL,
        "0", "2", PM_ALL_MOD, NULL, NULL
    },
    {
        "dm_realmode", "Monkey Mod Rocketmode (Bazooka Only)", "Monkey Mod",
        "Sets dm_realmode 2: bazooka-only gameplay with reduced splash and instant reload.",
        "Monkey Harris, Tical, Snap",
        KP_SCOPE_MMOD, KP_APPLY_MAP, COMPAT_ALL,
        "0", "2", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "bonus", "Monkey Mod Frag-Deficit Bonus Hits", "Monkey Mod",
        "Awards +2 frags when killing leaders with at least 5 more frags in Deathmatch.",
        "Monkey Harris, Tical, Snap",
        KP_SCOPE_MMOD, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "5", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "no_zoom", "Monkey Mod Disable FOV Zoom", "Monkey Mod",
        "Disables player toggle_zoom command when enabled.",
        "Monkey Harris, Tical, Snap",
        KP_SCOPE_MMOD, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "dm_ragdoll_corpses", "Monkey Mod Non-Blocking Deathmatch Corpses", "Monkey Mod",
        "Keeps dead bodies and gibs non-blocking in Deathmatch so client ragdolls do not stop shots or projectiles.",
        "Joyeuse",
        KP_SCOPE_MMOD, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "dm_gore", "Monkey Mod Deathmatch Dismemberment & Pain Skins", "Monkey Mod",
        "Applies body-part dismemberment and progressive pain skins (p1/p2) to players in Deathmatch.",
        "Joyeuse",
        KP_SCOPE_MMOD, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* General KPX Visuals, Audio & Controls */
    {
        "cl_armor_puff", "Armor Hit Sparks", "Graphics",
        "Shows silent dynamic-lit ricochet sparks when shots hit a player's armor.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_blood_lighting", "Dynamic & World Lighting on Blood", "Graphics",
        "Applies BSP lightmap, dynamic light, and flashlight illumination to blood particles and decals.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "r_entity_color", "Entity _color Tinting", "Graphics",
        "Applies mapper _color RGB tinting to map models (such as safebags, props, and pickups), brush entities, beams, flares, fire, smoke, and weather.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_hmg_muzzle", "Accurate HMG Muzzle Flash Timing", "Graphics",
        "Aligns the Heavy Machine Gun muzzle flash with each individual shot instead of drifting during bursts.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_hmg_sfx", "Per-Shot HMG Sound Effects", "Audio",
        "Plays individual Heavy Machine Gun shot sounds timed to actual shots and stopping immediately on death or empty clip.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "s_ext_audio", "MP3 & OGG Map Sound Effects and Music", "Audio",
        "Adds MP3 and OGG decoding for mapper target_speaker sound effects and worldspawn level music.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_SND, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "m_interpolate", "Legacy 1999 Mouse Filtering (m_interpolate)", "Controls",
        "Averages consecutive mouse reads as in 1999 retail Kingpin (ON in Vanilla 1.21, OFF in Patched and Full KPX for zero-latency aim).",
        "Id Software / Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_VANILLA, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_pistol_no_autoswitch", "No Auto-Switch From Modded/Selected Pistol", "Controls",
        "Prevents automatic weapon switching away from the pistol when it has a magazine mod or was manually selected.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_zoom_sens", "FOV-Scaled Zoom Mouse Sensitivity", "Controls",
        "Scales mouse sensitivity smoothly with zoomed FOV (tan(fov/2)/tan(base_fov/2)) and blocks server sensitivity overwrites while zoomed.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_taunt_anim_fix", "Taunt Interrupt & Leg Movement Fix", "Gameplay",
        "Allows firing or reloading to override active taunt animations and keeps leg animations running while taunting.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_fps_physics", "Framerate-Independent Physics & Jump Input Fix", "Gameplay",
        "Runs player movement on a fixed 12 ms timestep across all display framerates and fixes dropped jump, bunnyhop, and double-jump inputs while keeping smooth high-FPS camera motion.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* General KPX Gameplay & Server Options */
    {
        "sv_no_weapon_rng", "Deterministic Weapon Spread & Damage", "Gameplay",
        "Removes random variance from weapon spread, damage rolls, and armor hit resolution for consistent combat.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_melee_balance", "Balanced MP Melee Damage & 2x Backstab", "Gameplay",
        "Balances pipe (25) and crowbar (50) damage in multiplayer and grants 2x backstab bonus damage.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_killer_armor", "Multiplayer Killer Armor Display", "Gameplay",
        "Shows the victim their killer's remaining helmet, body, and leg armor on death (stacks inline with killer health in KPX; compact LH/HH/LB/HB/LL/HL on vanilla clients).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_killer_health", "Multiplayer Killer Health Display", "Gameplay",
        "Shows the victim their killer's remaining health on death (replaces MonkeyMod killer health inline in KPX; stacks with killer armor).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_respawn_time", "Global Player Respawn Timer (sec)", "Gameplay",
        "Sets minimum delay in seconds before players can respawn (respects higher worldspawn respawn_time map minimums).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "1", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "1", 0.0f, 60.0f, 0.5f
    },
    {
        "sv_item_timers", "World-Space Item Cooldown Wheels", "Gameplay",
        "Displays a subtle ghost icon and radial cooldown wheel at collected item spawn points showing what will respawn and when.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_respawn_armor", "Armor Respawn Timer (sec, -1=Stock 45s)", "Gameplay",
        "Overrides armor respawn time in seconds (-1 keeps stock 45s).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "-1", "-1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "-1", -1.0f, 600.0f, 5.0f
    },
    {
        "sv_respawn_health", "Health Respawn Timer (sec, -1=Stock 30/20s)", "Gameplay",
        "Overrides health pickup respawn time in seconds (-1 keeps stock 30s / 20s mega).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "-1", "-1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "-1", -1.0f, 600.0f, 5.0f
    },
    {
        "sv_respawn_mods", "Weapon Mods Respawn Timer (sec, -1=Stock 30s)", "Gameplay",
        "Overrides weapon modification pickup respawn time in seconds (-1 keeps stock 30s).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "-1", "-1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "-1", -1.0f, 600.0f, 5.0f
    },
    {
        "sv_respawn_weapons", "Weapons Respawn Timer (sec, -1=Stock 30s)", "Gameplay",
        "Overrides weapon pickup respawn time in seconds (-1 keeps stock 30s).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "-1", "-1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "-1", -1.0f, 600.0f, 5.0f
    },
    {
        "sv_respawn_ammo", "Ammo Respawn Timer (sec, -1=Stock 30s)", "Gameplay",
        "Overrides ammo pickup respawn time in seconds (-1 keeps stock 30s).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "-1", "-1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "-1", -1.0f, 600.0f, 5.0f
    },
    {
        "sv_respawn_powerups", "Powerups Respawn Timer (sec, -1=Stock 60/180s)", "Gameplay",
        "Overrides powerup respawn time in seconds (-1 keeps stock: 60s Adrenaline, 180s Pack).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "-1", "-1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "-1", -1.0f, 600.0f, 5.0f
    },
    {
        "sv_activate_range", "Short 1m Activate Range", "Gameplay",
        "Reduces the player use/activate distance from 192 units to ~1 meter for switches, cash transfers, and interactables.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_melee_cone", "Cone Melee Hit Detection", "Gameplay",
        "Uses a forward cone sweep timed to the end of the forward melee swing for reliable close-quarters hits.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_flame_hit", "Improved Flamethrower Hit Detection", "Gameplay",
        "Eliminates the close-range flamethrower muzzle deadzone so targets directly in front of the nozzle take consistent hits.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_magmod_drop_invuln", "Drop Spawn Invulnerability on Mag Mod Pickup", "Gameplay",
        "Immediately ends spawn protection when a player picks up a pistol magazine upgrade.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_persist_pistol_mods", "Persist Pistol Mods With Weapons Stay", "Gameplay",
        "Keeps pistol rate-of-fire, reload, and damage upgrades across pickups when weapons stay is enabled (excluding HMG cooling mod).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_fall_impact", "Velocity-Based Falling Damage", "Gameplay",
        "Takes the lesser of velocity-impact and stock Kingpin fall damage so harmless vanilla drops/rides never hurt while landing-jumps cannot amplify damage.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_dm_spawn_fix", "Deathmatch Spawn Point Selection Fix", "Gameplay",
        "Avoids re-spawning at the exact same spot or death location and fixes farthest-spawn selection.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* Mapping & Entity Extensions */
    {
        "g_props_model", "Generic props_model Mapper Entity", "Mapping",
        "Adds a generic props_model entity supporting any model, uncapped scale, and optional solidity (spawnflag 1 or 8).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "g_entity_scale", "Uncapped Point Entity Scale", "Mapping",
        "Allows the scale key on any visible point entity without the legacy 2.0x byte cap.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_allow_dm_entities", "Allow Singleplayer Entities in Deathmatch", "Mapping",
        "Allows standard map entities to spawn in Deathmatch unless flagged NOT_DEATHMATCH (still excludes SP episode triggers).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "g_unrestricted_keys", "Unrestricted Mapper Key/Values", "Mapping",
        "Removes arbitrary key clamps (including allowing negative trigger_hurt dmg values to heal up to max_health).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_dm_cutscenes", "Deathmatch Cutscene Cameras", "Mapping",
        "Enables per-client cutscene cameras in multiplayer maps with clean skip and disconnect cleanup.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "g_rat_no_damage", "Harmless Rats by Default (0 Damage)", "Mapping",
        "Makes placed and spawned rats (props_rat, props_rat_trigger, props_rat_spawner) deal 0 damage by default unless a mapper sets an explicit dmg value.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* Bagman */
    {
        "bm_cash_transfer", "Teammate Cash Transfer on Activate", "Bagman",
        "Pressing activate while aiming at a nearby teammate transfers carried cash up to their carry limit.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "bm_cash_models", "Cash Drop Bag Models ($30 Small / $100 Large)", "Bagman",
        "Uses a small cash bag model for dropped cash >= $30 and a large cash bag model for >= $100.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "bm_team_grenades", "Team-Colored Grenades & Glow", "Bagman",
        "Tints thrown grenades and their dynamic light glow in the thrower's team color (Dragons red / Nikki's Boyz yellow).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_bag_view", "First-Person Slung Money Bag Indicator", "Bagman",
        "Renders the carried stolen money bag on the left side of your first-person view (growing to a large sack at $100+).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "bm_cash_particles", "High-Cash Fluttering Dollar Particles", "Bagman",
        "Players carrying >= $100 emit fluttering dollar bills that settle into lit ground decals fading over 1 second.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "bm_bag_return_near", "Stolen Bag Auto-Return Near Home Safe (10m)", "Bagman",
        "Stolen bags dropped within 10 meters of their home safe return after 60 seconds (15 seconds in water/slime/lava).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "bm_bag_return_auto", "Instant Stolen Bag Return Very Close to Safe (3m)", "Bagman",
        "Stolen bags dropped within 3 meters of their home safe return immediately.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_bm_winner", "Bagman End-of-Game Winner & MVP Banner", "Bagman",
        "Displays a team-colored winner banner and team MVP ('Louie's house') top-center within titlesafe at match end.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "bm_team_softcoll", "Soft Teammate Collision", "Multiplayer",
        "Allows teammates in all team modes (including Crash) to pass through each other side-by-side with gentle slowdown and mutual sideways nudge while still standing on teammates' heads.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_easy_ladders", "Non-Sticky Ladder Movement", "Gameplay",
        "Lets players cleanly step away from or strafe off ladders even while climbing, and prevents accidental flypaper sticking when brushing past ladders.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_stealth_doors", "Silent Slow-Open Doors (Hold Activate)", "Gameplay",
        "Holding +activate opens doors 4x slower with no sound; releasing early finishes at full speed and plays the remaining portion of the door sound.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_pull_doors", "Pull-Open Doors Toward Player (Activate + Back)", "Gameplay",
        "Holding +activate while walking backwards pulls bidirectional rotating doors open toward the player (respects one-way doors).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_team_outline", "Teammate Outlines Through Walls", "Multiplayer",
        "Shows a team-colored outline around teammates through walls in team modes such as Bagman and Team Deathmatch (default OFF).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_auto_balance", "Auto-Balance Teams (0=Off, 1=Per Map, 2=Per Round)", "Multiplayer",
        "Rebalances teams using persistent historical skill + recent performance: 0 = Off, 1 = Per Map (default), 2 = Per Round.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "1", 0.0f, 2.0f, 1.0f
    },

    /* Crash */
    {
        "crash_quick_nade", "Crash Quick Grenade / Molotov Throw", "Crash",
        "Adds quicknade / +quicknade / throwgrenade command to throw equipped grenades or molotovs without switching weapons first.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_radar", "Crash Smooth High-FPS Vector Radar", "Crash",
        "Replaces the low-FPS icon radar with a smooth high-FPS top-left titlesafe vector radar with team, bomb, VIP, and elevation blips.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_radar_teammates", "Crash Teammate Radar Blips", "Crash",
        "Shows teammate positions on the Crash radar (default ON; when OFF only objectives, bombs, and spotted enemies appear).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_scope", "Crash Optical Sniper Scope Overlay", "Crash",
        "Draws a resolution- and aspect-ratio-independent circular optical scope mask and mil-dot reticle when zoomed with Crash sniper rifles (AWSM/MSG90).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_fast_equip", "Crash Fast & Team-Equalized Weapon Equip", "Crash",
        "Speeds up gun draw/equip animations (especially snipers) and equalizes paired team weapon draw/hide durations to the shorter length.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_nade_sync", "Crash Grenade / Molotov Arm Timing Sync", "Crash",
        "Synchronizes concussion grenade pin-pull and molotov lighter-ignition armed windows with their exact animation and SFX frames.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_sniper_hs", "Crash Fatal Sniper Headshots (Decapitation)", "Crash",
        "Sniper rifle (AWP/MSG90) headshots deal fatal one-shot damage through starting HP and helmet armor and blow the head off (default OFF).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_extra_models", "Crash Female & Runt Player Models", "Crash",
        "Allows female_chick and male_runt player models in Crash using adapted Crash team textures and world weapons.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_fix_corpses", "Crash Round-Reset Corpse Collision Fix", "Crash",
        "Clears solid, takedamage, movetype, think, die, and model state and unlinks corpses on round reset to prevent invisible blockers.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_easy_bomb", "Crash Easy Crouch+Activate Bomb Plant/Defuse", "Crash",
        "Crouching and holding +activate in a bomb site automatically switches to bomb or defuse kit and begins arming/disarming.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_bomb_lower", "Crash Bomb Lowering Animation While Planting", "Crash",
        "Slowly lowers the bomb model while planting (up to halfway to the floor), raises it at the same rate if retracting, and drops the placed bomb from that lowered height.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_bomb_retract", "Crash Retracting Bomb Plant/Defuse Bars", "Crash",
        "Releasing the plant or defuse button while still crouched in a valid bomb zone smoothly retracts the progress bar at the same rate it fills so progress can be resumed.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_team_outline", "Crash Teammate Outlines Through Walls", "Crash",
        "Shows a team-colored outline around teammates through walls in Crash (Crash Squad blue, Crenshaw Mafia red; default OFF).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_kick", "Crash Kick Button (Players, Doors & Surfaces)", "Crash",
        "Adds a bindable +kick button with 1st/3rd-person leg animations that jolts players/teammates (scaled by sprint speed, zero damage), kicks open movable rotating doors at 2x-3x speed with a loud door-bash sound, and makes surface impact noises.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_pointblank_2x", "Crash 2x Point-Blank Damage (0=Off, 1=Shotgun, 2=All)", "Crash",
        "Doubles point-blank weapon damage in Crash: 0 = Off, 1 = Shotgun only (default), 2 = All weapons (never stacks with melee 50 or backstab).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_SERVER_OPT, "1", 0.0f, 2.0f, 1.0f
    },
    {
        "crash_melee_50", "Crash Increased Melee Damage (50)", "Crash",
        "Sets Crash melee damage to 50 (does not stack with 2x point-blank damage).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_backstab", "Crash Instant Melee Backstab", "Crash",
        "Melee strikes from behind deal an instant kill in Crash (respecting friendly fire and godmode).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "jb_crash_bot_vip", "Crash Bots Can Be VIP", "Crash",
        "Allows JoyBots to be chosen as the Crash Squad VIP when humans are on Crash Squad (default OFF; ignored if no humans are on Crash Squad).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "jb_crash_bot_bomb", "Crash Bots Can Carry Bomb", "Crash",
        "Allows JoyBots to carry C4 on Crenshaw Mafia when humans are on Mafia (default OFF; ignored if no humans are on Mafia).",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_weap_order", "Crash Key-Number Weapon Cycle", "Crash",
        "Makes weapnext and weapprev cycle weapons in Crash key-number order (1 melee through 8 bomb/defuse) instead of raw itemlist order.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "crash_round_hold", "Crash Pre-Round Spawn Hold (3s)", "Crash",
        "Holds spawns for 3 seconds at round start (1 second if disabled) while always allowing weapon swaps before movement and firing unlock.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_team_arms", "Crash Player Model & Team View Arms", "Crash",
        "Adapts Crash first-person weapon view arms to match your chosen player model (thug, bitch, or runt) and team/VIP skin.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_gman_vip", "Crash HD G-Man VIP Model (by hypov8)", "Crash",
        "Replaces the Crash VIP player model with hypov8's HD G-Man / VIP suit model and radio backpack, paired automatically with its ragdoll rig (credit: hypov8). Disabled by default even in Full KPX.",
        "hypov8",
        KP_SCOPE_CLIENT, KP_APPLY_MAP, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_controls", "Crash Weapon Controls", "Crash",
        "Adds Sniper Scope, Kick, and Quicknade weapon binds to Options -> Customize Controls in Crash mode, with Crash defaults Q (Kick), Z (Scope), and G (Quicknade).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_countdown", "Crash Pre-Round Hold Countdown", "Crash",
        "Displays a clean upper-center countdown banner showing remaining pre-round movement-lock time at the start of Crash rounds.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "cl_crash_last_alive", "Crash Last-Alive Team Counter Glow", "Crash",
        "Shows a fast pulsing alert glow behind your team's '1' alive counter when you are the last surviving player on your team in Crash.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },

    /* Virtual Reality (OpenXR) */
    {
        "vr_enable", "VR Mode (OpenXR Stereo Headset)", "Virtual Reality",
        "Renders stereo 3D and floating HUD/menus directly to your OpenXR VR headset (Valve Index / SteamVR / Oculus / WMR) with 6DOF motion controllers or seated keyboard+mouse.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_controllers", "VR Motion Controllers (Index / Touch / Vive / WMR)", "Virtual Reality",
        "Enables 6DOF tracked VR hands (dominant hand weapon + laser sight, off-hand movement + flashlight, menu laser pointer, haptics). Automatically falls back to KB+M when controllers are off.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_handedness", "VR Left-Handed Mode (Swap Gun & Off-Hand)", "Virtual Reality",
        "Swaps dominant weapon/aim/turn hand and off-hand movement/flashlight controls for left-handed players.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_move_mode", "VR Head-Directed Movement (Off = Off-Hand)", "Virtual Reality",
        "Steers off-hand thumbstick movement relative to headset look direction instead of your off-hand controller orientation.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_laser", "VR Weapon Laser Sight", "Virtual Reality",
        "Draws a 3D laser sight and hit dot from your dominant VR controller so shots converge accurately with zero parallax (default OFF).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", 0u, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "sv_kpx_vr_cmds", "Server VR Hand/Aim Command Support", "Virtual Reality",
        "Allows KPX servers to accept 6DOF VR hand aim, lean, and melee commands from VR clients.",
        "Joyeuse",
        KP_SCOPE_BOTH, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_SERVER_OPT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_haptics", "VR Controller Haptics (Recoil, Hits, Menus)", "Virtual Reality",
        "Triggers tactile controller vibration for weapon fire, taking damage, snap turns, flashlight clicks, and menu interactions.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_vignette", "VR Motion Comfort Vignette (0 = Off)", "Virtual Reality",
        "Softly darkens peripheral vision while moving or smooth-turning in VR to reduce motion sickness (0.0 off to 1.0 strong).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0.0", "0.5", 0u, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "0.0", 0.0f, 1.0f, 0.1f
    },
    {
        "vr_comfort_nokick", "VR Comfort: Disable View Kick/Recoil", "Virtual Reality",
        "Suppresses camera kick/recoil jolts in VR while keeping the 3D weapon recoil visible, preventing horizon-shake nausea.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_kbm_pitch", "VR Keyboard+Mouse Aim Pitch & Decoupled Look", "Virtual Reality",
        "Lets vertical mouse movement pitch your aim and view while keeping crosshair, gun, and forward movement locked to mouse control as your headset looks around freely.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_supersample", "VR Eye Render Scale", "Virtual Reality",
        "Scales OpenXR per-eye render resolution (0.5 to 1.5; default 1.0 uses SteamVR's recommended resolution).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_VID, COMPAT_ALL,
        "1.0", "1.0", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "1.0", 0.5f, 1.5f, 0.1f
    },
    {
        "vr_hud_dist", "VR Floating HUD Distance (Meters)", "Virtual Reality",
        "Distance in meters to the crisp floating OpenXR HUD/menu layer (default 2.2m for comfortable stereo fusion).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "2.2", "2.2", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "2.2", 1.0f, 5.0f, 0.2f
    },
    {
        "vr_gui_scale", "VR GUI Size Multiplier", "Virtual Reality",
        "Scales the VR floating HUD and menu layer on top of Visual Options 'hud size' (default 2.0x for crisp readability).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "2.0", "2.0", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "2.0", 0.5f, 3.5f, 0.1f
    },
    {
        "vr_menu_stationary", "VR Stationary Menus (World-Locked)", "Virtual Reality",
        "Keeps open menus, console, Vote-O-Matic, and KPX Features pinned stationary in 3D space instead of moving with your head.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "1", PM_EXTFULL, NULL, NULL,
        KP_FEAT_BOOL, KP_SYNC_CLIENT, NULL, 0.0f, 1.0f, 1.0f
    },
    {
        "vr_worldscale", "VR World Scale (Units per Meter)", "Virtual Reality",
        "Maps real-world meters to Kingpin units (default 32 units/m; adjust if the world feels slightly too large or small).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "32", "32", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "32", 16.0f, 64.0f, 2.0f
    },
    {
        "vr_turn_snap", "VR Snap-Turn Degrees (0 = Smooth)", "Virtual Reality",
        "Snaps horizontal turns by this many degrees (e.g. 30 or 45) for VR comfort, or 0 for smooth turning.",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "0", "30", 0u, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "0", 0.0f, 90.0f, 15.0f
    },
    {
        "vr_turn_speed", "VR Smooth Turn Speed (Deg/Sec)", "Virtual Reality",
        "Horizontal smooth-turning speed for the dominant VR thumbstick when vr_turn_snap is 0 (default 150 deg/sec).",
        "Joyeuse",
        KP_SCOPE_CLIENT, KP_APPLY_LIVE, COMPAT_ALL,
        "150", "150", PM_EXTFULL, NULL, NULL,
        KP_FEAT_FLOAT, KP_SYNC_CLIENT, "150", 45.0f, 360.0f, 15.0f
    }
};

static int kp_stricmp (const char *a, const char *b)
{
    unsigned char ca, cb;

    if (!a || !b)
        return a == b ? 0 : (a ? 1 : -1);
    while (*a || *b)
    {
        ca = (unsigned char)tolower((unsigned char)*a);
        cb = (unsigned char)tolower((unsigned char)*b);
        if (ca != cb)
            return (int)ca - (int)cb;
        a++;
        b++;
    }
    return 0;
}

static void kp_copy_str (char *dst, int dst_size, const char *src)
{
    size_t len;

    if (!dst || dst_size <= 0)
        return;
    if (!src)
    {
        dst[0] = 0;
        return;
    }
    len = strlen(src);
    if ((int)len >= dst_size)
        len = (size_t)(dst_size - 1);
    memcpy(dst, src, len);
    dst[len] = 0;
}

static int kp_append_str (char *dst, int dst_size, const char *src)
{
    size_t cur, add;

    if (!dst || dst_size <= 0 || !src)
        return 0;
    cur = strlen(dst);
    add = strlen(src);
    if ((int)(cur + add) >= dst_size)
        return 0;
    memcpy(dst + cur, src, add + 1);
    return 1;
}

static int kp_safe_token (const char *s)
{
    const char *p;

    if (!s || !s[0])
        return 0;
    if (s[0] == '/' || s[0] == '\\')
        return 0;
    if (strstr(s, "..") != NULL)
        return 0;
    for (p = s; *p; p++)
    {
        if (*p == ':' || *p == '"' || *p == ';' || *p == '\r' || *p == '\n')
            return 0;
    }
    return 1;
}

int KP_FeatureCount (void)
{
    return (int)(sizeof(kp_feature_table) / sizeof(kp_feature_table[0]));
}

const kp_feature_t *KP_FeatureGet (int idx)
{
    if (idx < 0 || idx >= KP_FeatureCount())
        return NULL;
    return &kp_feature_table[idx];
}

int KP_FeatureFind (const char *cvar)
{
    int i, count;

    if (!cvar || !cvar[0])
        return -1;
    count = KP_FeatureCount();
    for (i = 0; i < count; i++)
    {
        if (kp_stricmp(kp_feature_table[i].cvar, cvar) == 0)
            return i;
    }
    return -1;
}

int KP_FeatureIsNumeric (const kp_feature_t *f)
{
    return (f && f->kind == KP_FEAT_FLOAT) ? 1 : 0;
}

int KP_FeatureIsServerOpt (const kp_feature_t *f)
{
    return (f && f->sync == KP_SYNC_SERVER_OPT) ? 1 : 0;
}

void KP_FormatFloat (float v, char *out, int out_size)
{
    char buf[64];
    char *dot, *end;

    if (!out || out_size <= 0)
        return;
    if (fabs((double)v) < 0.0005)
        v = 0.0f;
    _snprintf(buf, sizeof(buf), "%.3f", (double)v);
    buf[sizeof(buf) - 1] = 0;
    dot = strchr(buf, '.');
    if (dot)
    {
        end = buf + strlen(buf) - 1;
        while (end > dot && *end == '0')
            *end-- = 0;
        if (end == dot)
            *end = 0;
    }
    kp_copy_str(out, out_size, buf);
}

static float kp_feature_default_float (const kp_feature_t *f)
{
    if (!f)
        return 0.0f;
    if (f->val_default && f->val_default[0])
        return (float)atof(f->val_default);
    if (f->val_off && f->val_off[0])
        return (float)atof(f->val_off);
    return 0.0f;
}

static float kp_clamp_feature_float (const kp_feature_t *f, float v)
{
    if (!f)
        return v;
    if (f->max_val > f->min_val)
    {
        if (v < f->min_val) v = f->min_val;
        if (v > f->max_val) v = f->max_val;
    }
    return v;
}

static float kp_feature_preset_float (const kp_feature_t *f, int enabled)
{
    if (!f)
        return 0.0f;
    if (!enabled && f->val_off && f->val_off[0])
        return (float)atof(f->val_off);
    return kp_feature_default_float(f);
}

static const char *kp_feature_preset_str (const kp_feature_t *f, int enabled)
{
    if (!f)
        return "0";
    if (!enabled && f->val_off && f->val_off[0])
        return f->val_off;
    return f->val_default ? f->val_default : f->val_off;
}

float KP_ProfileGetFloat (const kp_profile_t *prof, int idx)
{
    const kp_feature_t *f = KP_FeatureGet(idx);
    if (!f)
        return 0.0f;
    if (f->kind == KP_FEAT_FLOAT)
    {
        if (prof && prof->has_custom[idx] && prof->custom_val[idx][0])
            return kp_clamp_feature_float(f, (float)atof(prof->custom_val[idx]));
        return kp_feature_preset_float(f, prof ? (prof->enabled[idx] ? 1 : 0) : 1);
    }
    if (!prof)
        return (float)atof(f->val_off);
    return (float)atof(prof->enabled[idx] ? f->val_on : f->val_off);
}

void KP_ProfileGetValue (const kp_profile_t *prof, int idx, char *out, int out_size)
{
    const kp_feature_t *f = KP_FeatureGet(idx);
    if (!out || out_size <= 0)
        return;
    out[0] = 0;
    if (!f)
        return;
    if (f->kind == KP_FEAT_FLOAT)
    {
        if (prof && prof->has_custom[idx] && prof->custom_val[idx][0])
            kp_copy_str(out, out_size, prof->custom_val[idx]);
        else
            kp_copy_str(out, out_size, kp_feature_preset_str(f, prof ? (prof->enabled[idx] ? 1 : 0) : 1));
        return;
    }
    kp_copy_str(out, out_size, (prof && prof->enabled[idx]) ? f->val_on : f->val_off);
}

void KP_ProfileSetFloat (kp_profile_t *prof, int idx, float v)
{
    const kp_feature_t *f = KP_FeatureGet(idx);
    float defv, offv;
    int has_distinct_off;

    if (!prof || !f)
        return;
    if (f->kind != KP_FEAT_FLOAT)
    {
        prof->enabled[idx] = (v != 0.0f) ? 1 : 0;
        prof->has_custom[idx] = 0;
        prof->custom_val[idx][0] = 0;
        return;
    }
    v = kp_clamp_feature_float(f, v);
    defv = kp_feature_default_float(f);
    offv = (f->val_off && f->val_off[0]) ? (float)atof(f->val_off) : defv;
    has_distinct_off = (fabs((double)(offv - defv)) >= 0.0005) ? 1 : 0;
    if (has_distinct_off && fabs((double)(v - offv)) < 0.0005)
    {
        prof->enabled[idx] = 0;
        prof->has_custom[idx] = 0;
        prof->custom_val[idx][0] = 0;
    }
    else if (fabs((double)(v - defv)) < 0.0005)
    {
        if (has_distinct_off)
            prof->enabled[idx] = 1;
        else if (f->preset_on_mask == 0u)
            prof->enabled[idx] = 0;
        prof->has_custom[idx] = 0;
        prof->custom_val[idx][0] = 0;
    }
    else
    {
        prof->has_custom[idx] = 1;
        KP_FormatFloat(v, prof->custom_val[idx], sizeof(prof->custom_val[idx]));
        prof->enabled[idx] = 1;
    }
}

void KP_ProfileResetFeature (kp_profile_t *prof, int idx)
{
    const kp_feature_t *f = KP_FeatureGet(idx);
    if (!prof || !f)
        return;
    prof->has_custom[idx] = 0;
    prof->custom_val[idx][0] = 0;
    if (f->kind == KP_FEAT_FLOAT)
    {
        unsigned bit = (prof->preset < KP_PRESET_CUSTOM) ? (1u << (unsigned)prof->preset) : PM_EXTFULL;
        prof->enabled[idx] = (f->preset_on_mask & bit) ? 1 : 0;
    }
}

const char *KP_ApplyLabel (kp_feat_apply_t apply)
{
    switch (apply)
    {
    case KP_APPLY_LIVE:    return "Live";
    case KP_APPLY_MAP:     return "Next Map";
    case KP_APPLY_VID:     return "Video Restart";
    case KP_APPLY_SND:     return "Audio Restart";
    case KP_APPLY_STARTUP: return "Restart Required";
    default:               return "Unknown";
    }
}

const char *KP_ScopeLabel (kp_feat_scope_t scope)
{
    switch (scope)
    {
    case KP_SCOPE_CLIENT: return "client";
    case KP_SCOPE_SERVER: return "server";
    case KP_SCOPE_BOTH:   return "both";
    case KP_SCOPE_KPDED2: return "kpded2";
    case KP_SCOPE_MMOD:   return "mmod";
    default:              return "unknown";
    }
}

const char *KP_PresetName (kp_preset_t preset)
{
    switch (preset)
    {
    case KP_PRESET_VANILLA:       return "Vanilla 1.21 (retail)";
    case KP_PRESET_MODERN_ONLINE: return "Patched (community patch)";
    case KP_PRESET_EXT_FULL:      return "Full KPX (all improvements, legacy-compatible)";
    case KP_PRESET_CUSTOM:        return "Custom";
    default:                      return "Custom";
    }
}

const char *KP_TargetName (kp_target_t target)
{
    switch (target)
    {
    case KP_TARGET_CLIENT:       return "Play Kingpin (Client)";
    case KP_TARGET_LISTEN:       return "Host Listen Server";
    case KP_TARGET_KPDED2_KPX:   return "Dedicated Server (kpded2 kpx)";
    case KP_TARGET_KPDED2_STOCK: return "External Stock kpded2";
    default:                     return "Play Kingpin (Client)";
    }
}

const char *KP_TargetExe (kp_target_t target)
{
    switch (target)
    {
    case KP_TARGET_KPDED2_KPX:
    case KP_TARGET_KPDED2_STOCK:
        return "kpded2.exe";
    case KP_TARGET_CLIENT:
    case KP_TARGET_LISTEN:
    default:
        return "kingpin.exe";
    }
}

void KP_ProfileInitPreset (kp_profile_t *prof, kp_preset_t preset, kp_target_t target)
{
    int i, count;
    unsigned bit;

    if (!prof)
        return;
    memset(prof, 0, sizeof(*prof));
    prof->target = target;
    prof->preset = preset;
    if (target == KP_TARGET_KPDED2_KPX || target == KP_TARGET_KPDED2_STOCK)
        kp_copy_str(prof->gamedir, sizeof(prof->gamedir), "mmod");
    else
        kp_copy_str(prof->gamedir, sizeof(prof->gamedir), "main");
    prof->maxclients = 32;
    prof->port = 31510;

    if (preset == KP_PRESET_CUSTOM)
        preset = KP_PRESET_MODERN_ONLINE;
    bit = 1u << (unsigned)preset;
    count = KP_FeatureCount();
    for (i = 0; i < count; i++)
    {
        prof->enabled[i] = (kp_feature_table[i].preset_on_mask & bit) ? 1 : 0;
        prof->has_custom[i] = 0;
        prof->custom_val[i][0] = 0;
    }

    KP_ProfileNormalize(prof);
}

void KP_ProfileNormalize (kp_profile_t *prof)
{
    int i, count, changed, pass;

    if (!prof)
        return;
    count = KP_FeatureCount();

    /* Stock kpded2 does not support Layer A (QBSP) or Layer B (KPX protocol) */
    if (prof->target == KP_TARGET_KPDED2_STOCK)
    {
        int idx_w = KP_FeatureFind("kp_extlimits_world");
        int idx_g = KP_FeatureFind("kp_extlimits_game");
        int idx_z = KP_FeatureFind("kp_zfar");
        if (idx_w >= 0) prof->enabled[idx_w] = 0;
        if (idx_g >= 0) prof->enabled[idx_g] = 0;
        if (idx_z >= 0) prof->enabled[idx_z] = 0;
    }

    for (pass = 0; pass < 4; pass++)
    {
        changed = 0;
        for (i = 0; i < count; i++)
        {
            const kp_feature_t *f = &kp_feature_table[i];
            if (!prof->enabled[i])
                continue;
            if (f->requires_cvar)
            {
                int req = KP_FeatureFind(f->requires_cvar);
                if (req >= 0 && !prof->enabled[req])
                {
                    prof->enabled[i] = 0;
                    changed = 1;
                }
            }
            if (f->conflicts_cvar && prof->enabled[i])
            {
                int conf = KP_FeatureFind(f->conflicts_cvar);
                if (conf >= 0 && prof->enabled[conf])
                {
                    prof->enabled[conf] = 0;
                    changed = 1;
                }
            }
        }
        if (!changed)
            break;
    }

    if (prof->maxclients < 1)
        prof->maxclients = 1;
    if (prof->maxclients > 256)
        prof->maxclients = 256;
    if (prof->port <= 0 || prof->port > 65535)
        prof->port = 31510;
    if (prof->num_packs < 0)
        prof->num_packs = 0;
    if (prof->num_packs > KP_MAX_PACKS)
        prof->num_packs = KP_MAX_PACKS;

    prof->preset = KP_ProfileDetectPreset(prof);
}

int KP_ProfileMatchesPreset (const kp_profile_t *prof, kp_preset_t preset)
{
    int i, count;
    unsigned bit;

    if (!prof || preset < KP_PRESET_VANILLA || preset >= KP_PRESET_CUSTOM)
        return 0;
    bit = 1u << (unsigned)preset;
    count = KP_FeatureCount();
    for (i = 0; i < count; i++)
    {
        const kp_feature_t *f = &kp_feature_table[i];
        if (f->kind == KP_FEAT_FLOAT)
        {
            unsigned char want = (f->preset_on_mask & bit) ? 1 : 0;
            float cur = KP_ProfileGetFloat(prof, i);
            float expected = kp_feature_preset_float(f, want);
            if (fabs((double)(cur - expected)) >= 0.0005)
                return 0;
            continue;
        }
        {
            unsigned char want = (f->preset_on_mask & bit) ? 1 : 0;
            if ((prof->enabled[i] ? 1 : 0) != want)
                return 0;
        }
    }
    return 1;
}

kp_preset_t KP_ProfileDetectPreset (const kp_profile_t *prof)
{
    if (KP_ProfileMatchesPreset(prof, KP_PRESET_VANILLA))
        return KP_PRESET_VANILLA;
    if (KP_ProfileMatchesPreset(prof, KP_PRESET_MODERN_ONLINE))
        return KP_PRESET_MODERN_ONLINE;
    if (KP_ProfileMatchesPreset(prof, KP_PRESET_EXT_FULL))
        return KP_PRESET_EXT_FULL;
    return KP_PRESET_CUSTOM;
}

void KP_ProfileFormatPackDirs (const kp_profile_t *prof, char *out, int out_size)
{
    int i, first = 1;

    if (!out || out_size <= 0)
        return;
    out[0] = 0;
    if (!prof)
        return;
    for (i = 0; i < prof->num_packs; i++)
    {
        if (!prof->pack_enabled[i] || !kp_safe_token(prof->pack_dirs[i]))
            continue;
        if (!first)
        {
            if (!kp_append_str(out, out_size, ";"))
                break;
        }
        if (!kp_append_str(out, out_size, prof->pack_dirs[i]))
            break;
        first = 0;
    }
}

static int kp_should_emit_cvar (const kp_profile_t *prof, const kp_feature_t *f)
{
    if (!prof || !f)
        return 0;
    if (prof->target == KP_TARGET_KPDED2_KPX || prof->target == KP_TARGET_KPDED2_STOCK)
    {
        if (f->scope == KP_SCOPE_CLIENT)
            return 0;
        if (kp_stricmp(f->cvar, "sv_allow_vote") == 0 ||
            kp_stricmp(f->cvar, "sv_allow_vote_server") == 0 ||
            kp_stricmp(f->cvar, "sv_kpx_advertise") == 0 ||
            kp_stricmp(f->cvar, "sv_kpx_force") == 0)
            return 0;
        if (prof->target == KP_TARGET_KPDED2_STOCK &&
            (kp_stricmp(f->cvar, "kp_extlimits_world") == 0 ||
             kp_stricmp(f->cvar, "kp_extlimits_game") == 0 ||
             kp_stricmp(f->cvar, "sv_require_kpx") == 0))
            return 0;
        if (f->scope == KP_SCOPE_MMOD && kp_stricmp(prof->gamedir, "mmod") != 0)
            return 0;
        return 1;
    }
    if (f->scope == KP_SCOPE_KPDED2)
        return 0;
    if (f->scope == KP_SCOPE_MMOD && kp_stricmp(prof->gamedir, "mmod") != 0)
        return 0;
    if (prof->target == KP_TARGET_CLIENT && f->scope == KP_SCOPE_SERVER)
        return 0;
    return 1;
}

static int g_last_load_recovered_bak = 0;

int KP_ProfileLastLoadRecoveredFromBak (void)
{
    return g_last_load_recovered_bak;
}

static long kp_file_size (const char *path)
{
    FILE *f;
    long sz = -1;

    if (!path || !path[0])
        return -1;
    f = fopen(path, "rb");
    if (!f)
        return -1;
    if (fseek(f, 0, SEEK_END) == 0)
        sz = ftell(f);
    fclose(f);
    return sz;
}

#ifndef _WIN32
static int kp_copy_file_atomic (const char *src, const char *dst)
{
    char tmp[1024];
    FILE *in, *out;
    char buf[4096];
    size_t nr;
    int ok = 1;

    in = fopen(src, "rb");
    if (!in)
        return 0;
    _snprintf(tmp, sizeof(tmp), "%s.tmp-%ld", dst, (long)getpid());
    tmp[sizeof(tmp) - 1] = 0;
    out = fopen(tmp, "wb");
    if (!out)
    {
        fclose(in);
        return 0;
    }
    while ((nr = fread(buf, 1, sizeof(buf), in)) > 0)
    {
        if (fwrite(buf, 1, nr, out) != nr)
        {
            ok = 0;
            break;
        }
    }
    if (ferror(in) || fflush(out) != 0 || ferror(out) || fclose(out) != 0)
        ok = 0;
    fclose(in);
    if (!ok || rename(tmp, dst) != 0)
    {
        remove(tmp);
        return 0;
    }
    return 1;
}
#endif

int KP_ProfileSave (const kp_profile_t *prof, const char *path)
{
    FILE *f;
    char packbuf[1024];
    char tmp[1024], bak[1024];
    int i, count;
    int ok = 1;

    if (!prof || !path || !path[0])
        return 0;

#ifdef _WIN32
    _snprintf(tmp, sizeof(tmp), "%s.tmp-%lu", path, (unsigned long)GetCurrentProcessId());
#else
    _snprintf(tmp, sizeof(tmp), "%s.tmp-%ld", path, (long)getpid());
#endif
    tmp[sizeof(tmp) - 1] = 0;
    _snprintf(bak, sizeof(bak), "%s.bak", path);
    bak[sizeof(bak) - 1] = 0;

    f = fopen(tmp, "w");
    if (!f)
        return 0;

    KP_ProfileFormatPackDirs(prof, packbuf, sizeof(packbuf));
    fprintf(f, "// Kingpin Extended Launcher Profile (valid Quake/Kingpin cfg)\n");
    fprintf(f, "// kp_meta schema=5\n");
    fprintf(f, "// kp_meta target=%d\n", (int)prof->target);
    fprintf(f, "// kp_meta preset=%d\n", (int)KP_ProfileDetectPreset(prof));
    fprintf(f, "// kp_meta gamedir=%s\n", prof->gamedir);
    fprintf(f, "// kp_meta map=%s\n", prof->map);
    fprintf(f, "// kp_meta maxclients=%d\n", prof->maxclients);
    fprintf(f, "// kp_meta port=%d\n", prof->port);
    fprintf(f, "// kp_meta extra_args=%s\n", prof->extra_args);
    for (i = 0; i < prof->num_packs; i++)
    {
        if (kp_safe_token(prof->pack_dirs[i]))
            fprintf(f, "// kp_meta pack=%d:%s\n", prof->pack_enabled[i] ? 1 : 0, prof->pack_dirs[i]);
    }
    fprintf(f, "\n");
    fprintf(f, "set kp_packdirs \"%s\"\n", packbuf);

    count = KP_FeatureCount();
    for (i = 0; i < count; i++)
    {
        const kp_feature_t *feat = &kp_feature_table[i];
        char valbuf[64];
        KP_ProfileGetValue(prof, i, valbuf, sizeof(valbuf));
        if (kp_should_emit_cvar(prof, feat))
            fprintf(f, "set %s \"%s\"\n", feat->cvar, valbuf);
        else if (feat->kind == KP_FEAT_FLOAT)
            fprintf(f, "// kp_meta fval=%s:%s\n", feat->cvar, valbuf);
        else
            fprintf(f, "// kp_meta feat=%s:%d\n", feat->cvar, prof->enabled[i] ? 1 : 0);
    }

    if (fflush(f) != 0)
        ok = 0;
    if (ferror(f))
        ok = 0;
    if (fclose(f) != 0)
        ok = 0;

    if (!ok || kp_file_size(tmp) <= 16)
    {
        remove(tmp);
        return 0;
    }

#ifdef _WIN32
    if (kp_file_size(path) > 16)
        CopyFileA(path, bak, FALSE);
    {
        int attempt, moved = 0;
        for (attempt = 0; attempt < 5; attempt++)
        {
            if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            {
                moved = 1;
                break;
            }
            {
                DWORD err = GetLastError();
                if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION)
                    break;
            }
            Sleep(20);
        }
        if (!moved)
        {
            remove(tmp);
            return 0;
        }
    }
#else
    if (kp_file_size(path) > 16)
        kp_copy_file_atomic(path, bak);
    if (rename(tmp, path) != 0)
    {
        remove(tmp);
        return 0;
    }
#endif
    return 1;
}

static void kp_trim_eol (char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = 0;
}

static const char *kp_skip_ws (const char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    return s;
}

static void kp_unquote (const char *src, char *dst, int dst_size)
{
    int i = 0;

    if (!dst || dst_size <= 0)
        return;
    src = kp_skip_ws(src);
    if (*src == '"')
    {
        src++;
        while (*src && *src != '"' && i < dst_size - 1)
            dst[i++] = *src++;
    }
    else
    {
        while (*src && *src != ' ' && *src != '\t' && i < dst_size - 1)
            dst[i++] = *src++;
    }
    dst[i] = 0;
}

static int kp_profile_load_one (kp_profile_t *prof, const char *path)
{
    FILE *f;
    char line[2048];
    int meta_schema = 0;
    int meta_preset = -1;
    int valid_lines = 0;
    int read_err = 0;
    unsigned char feat_seen[KP_MAX_FEATURES];
    unsigned char feat_val[KP_MAX_FEATURES];
    unsigned char feat_has_fval[KP_MAX_FEATURES];
    char feat_fval[KP_MAX_FEATURES][32];
    int i, count;

    if (!prof || !path || !path[0])
        return 0;
    if (kp_file_size(path) <= 0)
        return 0;
    f = fopen(path, "r");
    if (!f)
        return 0;

    KP_ProfileInitPreset(prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
    memset(feat_seen, 0, sizeof(feat_seen));
    memset(feat_val, 0, sizeof(feat_val));
    memset(feat_has_fval, 0, sizeof(feat_has_fval));
    memset(feat_fval, 0, sizeof(feat_fval));

    while (fgets(line, sizeof(line), f))
    {
        const char *p;
        kp_trim_eol(line);
        p = kp_skip_ws(line);
        if (!*p)
            continue;
        if (strncmp(p, "// kp_meta ", 11) == 0)
        {
            const char *kv = p + 11;
            valid_lines++;
            if (strncmp(kv, "schema=", 7) == 0)
            {
                meta_schema = atoi(kv + 7);
            }
            else if (strncmp(kv, "target=", 7) == 0)
            {
                int t = atoi(kv + 7);
                if (t >= KP_TARGET_CLIENT && t <= KP_TARGET_KPDED2_STOCK)
                    prof->target = (kp_target_t)t;
            }
            else if (strncmp(kv, "preset=", 7) == 0)
            {
                meta_preset = atoi(kv + 7);
            }
            else if (strncmp(kv, "gamedir=", 8) == 0)
            {
                kp_copy_str(prof->gamedir, sizeof(prof->gamedir), kv + 8);
            }
            else if (strncmp(kv, "map=", 4) == 0)
            {
                kp_copy_str(prof->map, sizeof(prof->map), kv + 4);
            }
            else if (strncmp(kv, "maxclients=", 11) == 0)
            {
                prof->maxclients = atoi(kv + 11);
            }
            else if (strncmp(kv, "port=", 5) == 0)
            {
                prof->port = atoi(kv + 5);
            }
            else if (strncmp(kv, "extra_args=", 11) == 0)
            {
                kp_copy_str(prof->extra_args, sizeof(prof->extra_args), kv + 11);
            }
            else if (strncmp(kv, "pack=", 5) == 0 && prof->num_packs < KP_MAX_PACKS)
            {
                const char *colon = strchr(kv + 5, ':');
                if (colon && kp_safe_token(colon + 1))
                {
                    prof->pack_enabled[prof->num_packs] = (atoi(kv + 5) != 0) ? 1 : 0;
                    kp_copy_str(prof->pack_dirs[prof->num_packs], sizeof(prof->pack_dirs[0]), colon + 1);
                    prof->num_packs++;
                }
            }
            else if (strncmp(kv, "fval=", 5) == 0)
            {
                const char *colon = strchr(kv + 5, ':');
                if (colon && colon > kv + 5)
                {
                    char fname[128];
                    size_t n = (size_t)(colon - (kv + 5));
                    int idx;
                    if (n >= sizeof(fname))
                        n = sizeof(fname) - 1;
                    memcpy(fname, kv + 5, n);
                    fname[n] = 0;
                    idx = KP_FeatureFind(fname);
                    if (idx >= 0)
                    {
                        feat_seen[idx] = 1;
                        feat_has_fval[idx] = 1;
                        kp_copy_str(feat_fval[idx], sizeof(feat_fval[idx]), colon + 1);
                    }
                }
            }
            else if (strncmp(kv, "feat=", 5) == 0)
            {
                const char *colon = strchr(kv + 5, ':');
                if (colon && colon > kv + 5)
                {
                    char fname[128];
                    size_t n = (size_t)(colon - (kv + 5));
                    int idx;
                    if (n >= sizeof(fname))
                        n = sizeof(fname) - 1;
                    memcpy(fname, kv + 5, n);
                    fname[n] = 0;
                    idx = KP_FeatureFind(fname);
                    if (idx >= 0)
                    {
                        feat_seen[idx] = 1;
                        feat_val[idx] = (atoi(colon + 1) != 0) ? 1 : 0;
                    }
                }
            }
            continue;
        }
        if (p[0] == '/' && p[1] == '/')
            continue;
        if (strncmp(p, "set ", 4) == 0 || strncmp(p, "seta ", 5) == 0)
        {
            char name[128], val[1024];
            int idx;
            const char *q = (p[3] == 'a') ? p + 5 : p + 4;
            valid_lines++;
            q = kp_skip_ws(q);
            kp_unquote(q, name, sizeof(name));
            while (*q && *q != ' ' && *q != '\t')
                q++;
            kp_unquote(q, val, sizeof(val));
            idx = KP_FeatureFind(name);
            if (idx >= 0)
            {
                const kp_feature_t *feat = &kp_feature_table[idx];
                feat_seen[idx] = 1;
                if (feat->kind == KP_FEAT_FLOAT)
                {
                    feat_has_fval[idx] = 1;
                    kp_copy_str(feat_fval[idx], sizeof(feat_fval[idx]), val);
                }
                else if (kp_stricmp(val, feat->val_on) == 0)
                    feat_val[idx] = 1;
                else if (kp_stricmp(val, feat->val_off) == 0)
                    feat_val[idx] = 0;
                else
                    feat_val[idx] = (atof(val) != 0.0) ? 1 : 0;
            }
        }
    }

    if (ferror(f))
        read_err = 1;
    fclose(f);

    /* Reject 0-byte, truncated, or garbage files instead of silently resetting user's preset */
    if (read_err || valid_lines == 0)
        return 0;

    count = KP_FeatureCount();
    if (meta_schema < 2)
    {
        /* One-time upgrade migration for legacy pre-schema-2 profiles:
         * reset all feature toggles to Full KPX while preserving non-feature fields
         * (target, gamedir, map, maxclients, port, extra_args, and packs). */
        unsigned bit = 1u << (unsigned)KP_PRESET_EXT_FULL;
        for (i = 0; i < count; i++)
        {
            prof->enabled[i] = (kp_feature_table[i].preset_on_mask & bit) ? 1 : 0;
            prof->has_custom[i] = 0;
            prof->custom_val[i][0] = 0;
        }
    }
    else
    {
        /* Schema >= 2 migration: seed defaults from saved preset (0/1/2)
         * before applying per-cvar overrides so existing checkboxes are preserved and new toggles/numeric
         * defaults do not flip saved Vanilla/Patched/Full KPX profiles into Custom. */
        kp_preset_t seed = KP_PRESET_EXT_FULL;
        unsigned bit;
        if (meta_preset == KP_PRESET_VANILLA ||
            meta_preset == KP_PRESET_MODERN_ONLINE ||
            meta_preset == KP_PRESET_EXT_FULL)
            seed = (kp_preset_t)meta_preset;
        bit = 1u << (unsigned)seed;
        for (i = 0; i < count; i++)
        {
            const kp_feature_t *feat = &kp_feature_table[i];
            prof->has_custom[i] = 0;
            prof->custom_val[i][0] = 0;
            prof->enabled[i] = (feat->preset_on_mask & bit) ? 1 : 0;
            if (feat->kind == KP_FEAT_FLOAT)
            {
                if (feat_seen[i] && feat_has_fval[i])
                {
                    float fv = (float)atof(feat_fval[i]);
                    /* Schema < 4 migration: cl_autorecord and sv_autorecord were boolean 0/1 with separate caps (20 / 50) */
                    if (meta_schema < 4 && fabs((double)(fv - 1.0f)) < 0.0005)
                    {
                        if (kp_stricmp(feat->cvar, "cl_autorecord") == 0)
                            fv = 20.0f;
                        else if (kp_stricmp(feat->cvar, "sv_autorecord") == 0)
                            fv = 50.0f;
                    }
                    KP_ProfileSetFloat(prof, i, fv);
                }
                else if (feat_seen[i])
                    prof->enabled[i] = feat_val[i];
            }
            else if (feat_seen[i])
            {
                /* Schema < 5 migration: vr_laser was dead default-ON in Full KPX and is now default-OFF */
                if (meta_schema < 5 && meta_preset == KP_PRESET_EXT_FULL
                    && kp_stricmp(feat->cvar, "vr_laser") == 0)
                    prof->enabled[i] = 0;
                else
                    prof->enabled[i] = feat_val[i];
            }
        }
        /* Schema < 5 migration: if legacy profile explicitly enabled r_bloom without r_post, enable r_post */
        if (meta_schema < 5)
        {
            int i_bl = KP_FeatureFind("r_bloom");
            int i_po = KP_FeatureFind("r_post");
            if (i_bl >= 0 && i_po >= 0 && feat_seen[i_bl] && prof->enabled[i_bl] && !feat_seen[i_po])
                prof->enabled[i_po] = 1;
        }
    }

    KP_ProfileNormalize(prof);
    return 1;
}

int KP_ProfileLoad (kp_profile_t *prof, const char *path)
{
    char bak[1024];

    g_last_load_recovered_bak = 0;
    if (!prof || !path || !path[0])
        return 0;
    if (kp_profile_load_one(prof, path))
        return 1;

    _snprintf(bak, sizeof(bak), "%s.bak", path);
    bak[sizeof(bak) - 1] = 0;
    if (kp_profile_load_one(prof, bak))
    {
        g_last_load_recovered_bak = 1;
        return 1;
    }
    return 0;
}

int KP_ProfileBuildArgs (const kp_profile_t *prof, const char *profile_rel,
                         char *out_exe, int exe_size,
                         char *out_args, int args_size)
{
    char packbuf[1024], tmp[1024];
    int is_ded;

    if (!prof || !out_exe || !out_args || exe_size <= 0 || args_size <= 0)
        return 0;

    kp_copy_str(out_exe, exe_size, KP_TargetExe(prof->target));
    out_args[0] = 0;
    is_ded = (prof->target == KP_TARGET_KPDED2_KPX || prof->target == KP_TARGET_KPDED2_STOCK);

    if (prof->gamedir[0] && kp_stricmp(prof->gamedir, "main") != 0 && kp_safe_token(prof->gamedir))
    {
        _snprintf(tmp, sizeof(tmp), "+set game %s", prof->gamedir);
        tmp[sizeof(tmp) - 1] = 0;
        if (!kp_append_str(out_args, args_size, tmp))
            return 0;
    }

    KP_ProfileFormatPackDirs(prof, packbuf, sizeof(packbuf));
    if (packbuf[0] && prof->target != KP_TARGET_KPDED2_STOCK)
    {
        if (out_args[0] && !kp_append_str(out_args, args_size, " "))
            return 0;
        _snprintf(tmp, sizeof(tmp), "+set kp_packdirs %s", packbuf);
        tmp[sizeof(tmp) - 1] = 0;
        if (!kp_append_str(out_args, args_size, tmp))
            return 0;
    }

    if (profile_rel && profile_rel[0] && kp_safe_token(profile_rel))
    {
        if (out_args[0] && !kp_append_str(out_args, args_size, " "))
            return 0;
        if (prof->target == KP_TARGET_KPDED2_STOCK)
            _snprintf(tmp, sizeof(tmp), "+exec %s", profile_rel);
        else
            _snprintf(tmp, sizeof(tmp), "+set kp_profile %s", profile_rel);
        tmp[sizeof(tmp) - 1] = 0;
        if (!kp_append_str(out_args, args_size, tmp))
            return 0;
    }

    if (prof->target == KP_TARGET_LISTEN || is_ded)
    {
        if (prof->maxclients > 1)
        {
            if (out_args[0] && !kp_append_str(out_args, args_size, " "))
                return 0;
            _snprintf(tmp, sizeof(tmp), "+set maxclients %d", prof->maxclients);
            tmp[sizeof(tmp) - 1] = 0;
            if (!kp_append_str(out_args, args_size, tmp))
                return 0;
        }
        if (prof->port > 0 && prof->port != 31510)
        {
            if (out_args[0] && !kp_append_str(out_args, args_size, " "))
                return 0;
            _snprintf(tmp, sizeof(tmp), "+set port %d", prof->port);
            tmp[sizeof(tmp) - 1] = 0;
            if (!kp_append_str(out_args, args_size, tmp))
                return 0;
        }
        if (prof->map[0] && kp_safe_token(prof->map))
        {
            if (out_args[0] && !kp_append_str(out_args, args_size, " "))
                return 0;
            _snprintf(tmp, sizeof(tmp), "+map %s", prof->map);
            tmp[sizeof(tmp) - 1] = 0;
            if (!kp_append_str(out_args, args_size, tmp))
                return 0;
        }
    }

    if (prof->extra_args[0])
    {
        if (out_args[0] && !kp_append_str(out_args, args_size, " "))
            return 0;
        if (!kp_append_str(out_args, args_size, prof->extra_args))
            return 0;
    }

    return 1;
}

static void kp_write_json_str (FILE *f, const char *s)
{
    fputc('"', f);
    if (s)
    {
        for (; *s; s++)
        {
            if (*s == '"' || *s == '\\')
                fputc('\\', f);
            fputc(*s, f);
        }
    }
    fputc('"', f);
}

int KP_FeaturesWriteJSON (const char *path)
{
    FILE *f;
    int close_it = 0;
    int i, count;

    if (!path || !path[0] || strcmp(path, "-") == 0)
    {
        f = stdout;
    }
    else
    {
        f = fopen(path, "w");
        if (!f)
            return 0;
        close_it = 1;
    }

    count = KP_FeatureCount();
    fprintf(f, "{\n  \"schema\": 5,\n  \"features\": [\n");
    for (i = 0; i < count; i++)
    {
        const kp_feature_t *feat = &kp_feature_table[i];
        fprintf(f, "    {\n");
        fprintf(f, "      \"cvar\": "); kp_write_json_str(f, feat->cvar); fprintf(f, ",\n");
        fprintf(f, "      \"label\": "); kp_write_json_str(f, feat->label); fprintf(f, ",\n");
        fprintf(f, "      \"category\": "); kp_write_json_str(f, feat->category); fprintf(f, ",\n");
        fprintf(f, "      \"description\": "); kp_write_json_str(f, feat->description); fprintf(f, ",\n");
        fprintf(f, "      \"contributor\": "); kp_write_json_str(f, feat->contributor); fprintf(f, ",\n");
        fprintf(f, "      \"scope\": "); kp_write_json_str(f, KP_ScopeLabel(feat->scope)); fprintf(f, ",\n");
        fprintf(f, "      \"apply\": "); kp_write_json_str(f, KP_ApplyLabel(feat->apply)); fprintf(f, ",\n");
        fprintf(f, "      \"kind\": "); kp_write_json_str(f, feat->kind == KP_FEAT_FLOAT ? "float" : "bool"); fprintf(f, ",\n");
        fprintf(f, "      \"sync\": "); kp_write_json_str(f, feat->sync == KP_SYNC_SERVER_OPT ? "server_opt" : "client"); fprintf(f, ",\n");
        fprintf(f, "      \"compat_flags\": %u,\n", feat->compat_flags);
        fprintf(f, "      \"val_off\": "); kp_write_json_str(f, feat->val_off); fprintf(f, ",\n");
        fprintf(f, "      \"val_on\": "); kp_write_json_str(f, feat->val_on); fprintf(f, ",\n");
        if (feat->kind == KP_FEAT_FLOAT)
        {
            fprintf(f, "      \"val_default\": "); kp_write_json_str(f, feat->val_default ? feat->val_default : feat->val_off); fprintf(f, ",\n");
            fprintf(f, "      \"min_val\": %.3f,\n", (double)feat->min_val);
            fprintf(f, "      \"max_val\": %.3f,\n", (double)feat->max_val);
            fprintf(f, "      \"step\": %.3f,\n", (double)feat->step);
        }
        fprintf(f, "      \"preset_on_mask\": %u,\n", feat->preset_on_mask);
        fprintf(f, "      \"requires\": ");
        if (feat->requires_cvar) kp_write_json_str(f, feat->requires_cvar); else fprintf(f, "null");
        fprintf(f, ",\n");
        fprintf(f, "      \"conflicts\": ");
        if (feat->conflicts_cvar) kp_write_json_str(f, feat->conflicts_cvar); else fprintf(f, "null");
        fprintf(f, "\n    }%s\n", (i + 1 < count) ? "," : "");
    }
    fprintf(f, "  ]\n}\n");

    if (close_it)
        fclose(f);
    return 1;
}
