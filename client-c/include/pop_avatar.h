#ifndef POP_AVATAR_H
#define POP_AVATAR_H

#include "pop_arena.h"
#include "pop_xml.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define POP_RIG_MAX_PARTS   32
#define POP_RIG_MAX_SPRINGS 8
#define POP_RIG_MAX_LIMBS   4
#define POP_ANIM_MAX_TRACKS 12
#define POP_AVATAR_MAX_CMDS 32

typedef enum PopAvatarJointId {
    POP_JOINT_BODY = 0,
    POP_JOINT_NECK,
    POP_JOINT_HEAD,
    POP_JOINT_HAIR,
    POP_JOINT_PACK,
    POP_JOINT_ARM1,
    POP_JOINT_HAND1,
    POP_JOINT_ITEM,
    POP_JOINT_ARM2,
    POP_JOINT_HAND2,
    POP_JOINT_ITEM2,
    POP_JOINT_LEG1,
    POP_JOINT_FOOT1,
    POP_JOINT_LEG2,
    POP_JOINT_FOOT2,
    POP_JOINT_COUNT
} PopAvatarJointId;

typedef enum PopPartSlot {
    POP_SLOT_HEADSKIN = 0,
    POP_SLOT_BODYSKIN,
    POP_SLOT_EYES,
    POP_SLOT_MOUTH,
    POP_SLOT_MARKS,
    POP_SLOT_FACIAL,
    POP_SLOT_HAIR,
    POP_SLOT_SHIRT,
    POP_SLOT_PANTS,
    POP_SLOT_OVERSHIRT,
    POP_SLOT_OVERPANTS,
    POP_SLOT_PACK,
    POP_SLOT_ITEM,
    POP_SLOT_ITEM2,
    POP_SLOT_HAND,
    POP_SLOT_FOOT,
    POP_SLOT_COUNT
} PopPartSlot;

typedef enum PopAnimId {
    POP_ANIM_STAND = 0,
    POP_ANIM_WALK  = 1,
    POP_ANIM_JUMP  = 2,
    POP_ANIM_COUNT = 3
} PopAnimId;

typedef struct PopRigPart {
    char id[24];
    char part_type[24];
    PopAvatarJointId joint;
    bool is_graphic;
    bool optional;
} PopRigPart;

typedef struct PopSpringDef {
    PopAvatarJointId part;
    PopAvatarJointId leader;
    float offset_x;
    float offset_y;
    float spring_k;
    float damp;
    bool rotate_by_leader;
} PopSpringDef;

typedef struct PopLimbDef {
    PopAvatarJointId part;
    PopAvatarJointId leader;
    float line_width;
    float max_dist;
    float offset;
    bool bend_forward;
} PopLimbDef;

typedef struct PopRig {
    float scale;
    float edge_top;
    float edge_bottom;
    float edge_left;
    float edge_right;

    PopRigPart parts[POP_RIG_MAX_PARTS];
    size_t part_count;

    PopSpringDef springs[POP_RIG_MAX_SPRINGS];
    size_t spring_count;

    PopLimbDef limbs[POP_RIG_MAX_LIMBS];
    size_t limb_count;
} PopRig;

typedef struct PopJointTransform {
    float x;
    float y;
    float rot_deg;
} PopJointTransform;

typedef struct PopAnimTrack {
    PopAvatarJointId joint;
    uint16_t frame_count;
    PopJointTransform *frames;
} PopAnimTrack;

typedef struct PopAnimClip {
    uint16_t duration;
    uint16_t loop_start;
    float fps;
    bool loops;
    PopAnimTrack tracks[POP_ANIM_MAX_TRACKS];
    size_t track_count;
} PopAnimClip;

typedef struct PopAnimSet {
    PopAnimClip clips[POP_ANIM_COUNT];
    bool loaded[POP_ANIM_COUNT];
} PopAnimSet;

typedef struct PopAnimPose {
    PopJointTransform joints[POP_JOINT_COUNT];
} PopAnimPose;

typedef struct PopAvatarLook {
    char id[64];
    uint32_t skin_color;
    uint32_t hair_color;
    char gender[16];
    char eye_state[24];
    char parts[POP_SLOT_COUNT][48];
} PopAvatarLook;

typedef enum PopDrawCmdKind {
    POP_DRAW_LIMB = 0,
    POP_DRAW_PART = 1
} PopDrawCmdKind;

typedef enum PopTintMode {
    POP_TINT_NONE = 0,
    POP_TINT_SKIN = 1,
    POP_TINT_HAIR = 2
} PopTintMode;

typedef struct PopAvatarDrawCmd {
    PopDrawCmdKind kind;
    PopPartSlot slot;
    PopAvatarJointId joint;
    PopTintMode tint_mode;
    uint32_t tint_rgb;
    uint32_t outline_rgb;

    /* Rig-space transform for POP_DRAW_PART. */
    float x;
    float y;
    float rot_deg;

    /* Rig-space quadratic Bezier endpoints and control point for POP_DRAW_LIMB. */
    float x0;
    float y0;
    float cx;
    float cy;
    float x1;
    float y1;
    float line_width;

    char part_name[48];
} PopAvatarDrawCmd;

/* Asset folder name matching resources/assets/entity/character/<folder>/<part>.zip. */
const char *pop_avatar_slot_folder(PopPartSlot slot);

/* Populate PopRig with human.bundle.xml defaults. */
void pop_rig_init_defaults(PopRig *out_rig);

/* Parse human.bundle.xml into out_rig using arena for temporary XML DOM. */
bool pop_rig_parse_bundle(pop_arena_t *arena, const char *xml, size_t len, PopRig *out_rig);

/* Populate PopAnimSet with baseline stand/walk/jump poses from stand.xml defaults. */
void pop_anim_init_defaults(pop_arena_t *arena, PopAnimSet *out_set);

/* Parse navigation.bundle.xml (stand.xml, walk.xml, jump.xml) into out_set. */
bool pop_anim_parse_bundle(pop_arena_t *arena, const char *xml, size_t len, PopAnimSet *out_set);

/* Evaluate interpolated rig joint transforms at time_sec for anim_id. */
void pop_anim_sample(const PopRig *rig, const PopAnimSet *anims, PopAnimId anim_id,
                     float time_sec, PopAnimPose *out_pose);

/* Populate PopAvatarLook with skinDefault.xml values. */
void pop_avatar_look_init_defaults(PopAvatarLook *out_look);

/* Parse a <skin> XML node into out_look (keeping defaults for omitted tags). */
void pop_avatar_parse_skin_node(const pop_xml_node_t *skin_node, PopAvatarLook *out_look);

/*
 * Parse <npc> entries from either standalone npcs.xml or a merged scene bundle
 * (<merged><file path="/npcs.xml"><npcs>...</npcs></file></merged>).
 * Returns the number of looks written to out_looks.
 */
size_t pop_avatar_parse_npcs_xml(pop_arena_t *arena, const char *xml, size_t len,
                                 PopAvatarLook *out_looks, size_t max_looks);

/* Parse a comma-separated Poptropica look string into out_look. */
bool pop_avatar_parse_look_string(const char *look_str, PopAvatarLook *out_look);

/*
 * Emit draw commands in exact Poptropica z-order:
 *   1. Back pack / back item2
 *   2. Back arm curve (arm2 -> hand2) + hand2 GAF sprite
 *   3. Back leg curve (leg2 -> foot2) + foot2 GAF sprite
 *   4. bodySkin + pants + shirt + overpants + overshirt GAF sprites
 *   5. Front leg curve (leg1 -> foot1) + foot1 GAF sprite
 *   6. headSkin + eyes + mouth + marks + facial + hair GAF sprites
 *   7. Front arm curve (arm1 -> hand1) + hand1 + item GAF sprites
 */
size_t pop_avatar_emit_draw_order(const PopRig *rig, const PopAnimPose *pose,
                                  const PopAvatarLook *look,
                                  PopAvatarDrawCmd *out_cmds, size_t max_cmds);

#endif
