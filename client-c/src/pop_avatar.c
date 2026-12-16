#include "pop_avatar.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define POP_PI 3.14159265358979323846f

static void copy_slice(pop_str_t s, char *dst, size_t cap) {
    if (!dst || cap == 0) {
        return;
    }
    s = pop_str_trim(s);
    if (!s.data || s.len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t n = s.len < (cap - 1) ? s.len : (cap - 1);
    memcpy(dst, s.data, n);
    dst[n] = '\0';
}

static void copy_cstr(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static char ascii_tolower_ch(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool ascii_ieq_n(const char *a, size_t alen, const char *b) {
    if (!a || !b) return false;
    size_t blen = strlen(b);
    if (alen != blen) return false;
    for (size_t i = 0; i < alen; i++) {
        if (ascii_tolower_ch(a[i]) != ascii_tolower_ch(b[i])) return false;
    }
    return true;
}

/*
 * Normalize get_avatar_parts.php / XML eyeState values such as open_male,
 * open_female, squint_male, squint_female, casual, angry, and happy to their
 * canonical base state so eyes always render with the real eyes.gaf asset.
 */
static bool normalize_eye_state_cstr(const char *raw, char *out_norm, size_t cap) {
    if (!raw || !raw[0]) return false;
    size_t len = strlen(raw);
    if (len > 5 && ascii_ieq_n(raw + len - 5, 5, "_male")) {
        len -= 5;
    } else if (len > 7 && ascii_ieq_n(raw + len - 7, 7, "_female")) {
        len -= 7;
    }
    static const char *const kStates[] = {
        "open", "squint", "casual", "angry", "happy",
        "mean", "cry", "laugh", "blink", "closed"
    };
    for (size_t i = 0; i < sizeof(kStates) / sizeof(kStates[0]); i++) {
        if (ascii_ieq_n(raw, len, kStates[i])) {
            if (out_norm && cap > 0) {
                copy_cstr(kStates[i], out_norm, cap);
            }
            return true;
        }
    }
    return false;
}

static bool joint_from_str(pop_str_t s, PopAvatarJointId *out_id) {
    s = pop_str_trim(s);
    if (pop_str_eq(s, "body"))  { *out_id = POP_JOINT_BODY;  return true; }
    if (pop_str_eq(s, "neck"))  { *out_id = POP_JOINT_NECK;  return true; }
    if (pop_str_eq(s, "head"))  { *out_id = POP_JOINT_HEAD;  return true; }
    if (pop_str_eq(s, "hair"))  { *out_id = POP_JOINT_HAIR;  return true; }
    if (pop_str_eq(s, "pack"))  { *out_id = POP_JOINT_PACK;  return true; }
    if (pop_str_eq(s, "arm1"))  { *out_id = POP_JOINT_ARM1;  return true; }
    if (pop_str_eq(s, "hand1")) { *out_id = POP_JOINT_HAND1; return true; }
    if (pop_str_eq(s, "item"))  { *out_id = POP_JOINT_ITEM;  return true; }
    if (pop_str_eq(s, "arm2"))  { *out_id = POP_JOINT_ARM2;  return true; }
    if (pop_str_eq(s, "hand2")) { *out_id = POP_JOINT_HAND2; return true; }
    if (pop_str_eq(s, "item2")) { *out_id = POP_JOINT_ITEM2; return true; }
    if (pop_str_eq(s, "leg1"))  { *out_id = POP_JOINT_LEG1;  return true; }
    if (pop_str_eq(s, "foot1")) { *out_id = POP_JOINT_FOOT1; return true; }
    if (pop_str_eq(s, "leg2"))  { *out_id = POP_JOINT_LEG2;  return true; }
    if (pop_str_eq(s, "foot2")) { *out_id = POP_JOINT_FOOT2; return true; }
    return false;
}

static uint32_t darken_rgb(uint32_t rgb, float factor) {
    uint32_t r = (uint32_t)((float)((rgb >> 16) & 0xFFu) * factor);
    uint32_t g = (uint32_t)((float)((rgb >> 8) & 0xFFu) * factor);
    uint32_t b = (uint32_t)((float)(rgb & 0xFFu) * factor);
    if (r > 255u) r = 255u;
    if (g > 255u) g = 255u;
    if (b > 255u) b = 255u;
    return (r << 16) | (g << 8) | b;
}

const char *pop_avatar_slot_folder(PopPartSlot slot) {
    switch (slot) {
        case POP_SLOT_HEADSKIN:  return "headSkin";
        case POP_SLOT_BODYSKIN:  return "bodySkin";
        case POP_SLOT_EYES:      return "eyes";
        case POP_SLOT_MOUTH:     return "mouth";
        case POP_SLOT_MARKS:     return "marks";
        case POP_SLOT_FACIAL:    return "facial";
        case POP_SLOT_HAIR:      return "hair";
        case POP_SLOT_SHIRT:     return "shirt";
        case POP_SLOT_PANTS:     return "pants";
        case POP_SLOT_OVERSHIRT: return "overshirt";
        case POP_SLOT_OVERPANTS: return "overpants";
        case POP_SLOT_PACK:      return "pack";
        case POP_SLOT_ITEM:      return "item";
        case POP_SLOT_ITEM2:     return "item";
        case POP_SLOT_HAND:      return "hand";
        case POP_SLOT_FOOT:      return "foot";
        default:                 return "";
    }
}

void pop_rig_init_defaults(PopRig *out_rig) {
    if (!out_rig) {
        return;
    }
    memset(out_rig, 0, sizeof(*out_rig));
    out_rig->scale = 0.36f;
    out_rig->edge_top = -170.0f;
    out_rig->edge_bottom = 100.0f;
    out_rig->edge_left = -30.0f;
    out_rig->edge_right = 30.0f;

    /* Default springConfig.xml relationships for human variant. */
    out_rig->spring_count = 5;
    out_rig->springs[0] = (PopSpringDef){ POP_JOINT_HEAD,  POP_JOINT_NECK,  -17.0f, -72.0f, 0.5f, 0.55f, true };
    out_rig->springs[1] = (PopSpringDef){ POP_JOINT_HAIR,  POP_JOINT_HEAD,   11.0f, -10.0f, 2.4f, 0.50f, true };
    out_rig->springs[2] = (PopSpringDef){ POP_JOINT_PACK,  POP_JOINT_BODY,   15.0f, -10.0f, 0.3f, 0.70f, false };
    out_rig->springs[3] = (PopSpringDef){ POP_JOINT_ITEM,  POP_JOINT_HAND1,  -4.0f,  -4.0f, 0.5f, 0.50f, false };
    out_rig->springs[4] = (PopSpringDef){ POP_JOINT_ITEM2, POP_JOINT_HAND2,  -4.0f,  -4.0f, 0.5f, 0.50f, false };

    /* Default drawLimbConfig.xml definitions for human variant. */
    out_rig->limb_count = 4;
    out_rig->limbs[0] = (PopLimbDef){ POP_JOINT_ARM1, POP_JOINT_HAND1, 4.0f, 80.0f, -36.0f, false };
    out_rig->limbs[1] = (PopLimbDef){ POP_JOINT_ARM2, POP_JOINT_HAND2, 4.0f, 80.0f, -36.0f, false };
    out_rig->limbs[2] = (PopLimbDef){ POP_JOINT_LEG1, POP_JOINT_FOOT1, 4.0f, 80.0f, -36.0f, true };
    out_rig->limbs[3] = (PopLimbDef){ POP_JOINT_LEG2, POP_JOINT_FOOT2, 4.0f, 80.0f, -36.0f, true };
}

bool pop_rig_parse_bundle(pop_arena_t *arena, const char *xml, size_t len, PopRig *out_rig) {
    if (!arena || !xml || len == 0 || !out_rig) {
        return false;
    }
    pop_rig_init_defaults(out_rig);

    pop_xml_doc_t doc;
    if (!pop_xml_parse(arena, xml, len, &doc) || !doc.root) {
        return false;
    }

    bool parsed_any = false;
    for (const pop_xml_node_t *f = doc.root->first_child; f; f = f->next_sibling) {
        if (!pop_str_eq(f->tag, "file")) {
            continue;
        }
        pop_str_t fpath = { NULL, 0 };
        if (!pop_xml_get_attr(f, "path", &fpath)) {
            continue;
        }

        if (pop_str_eq(fpath, "/rigDefault.xml")) {
            const pop_xml_node_t *ch_node = pop_xml_find_child(f, "character");
            const pop_xml_node_t *parts_node = pop_xml_find_child(ch_node, "parts");
            if (parts_node) {
                out_rig->part_count = 0;
                for (const pop_xml_node_t *p = parts_node->first_child; p; p = p->next_sibling) {
                    if (!pop_str_eq(p->tag, "part") || out_rig->part_count >= POP_RIG_MAX_PARTS) {
                        continue;
                    }
                    PopRigPart *rp = &out_rig->parts[out_rig->part_count];
                    memset(rp, 0, sizeof(*rp));
                    pop_str_t id_attr = { NULL, 0 };
                    pop_xml_get_attr(p, "id", &id_attr);
                    copy_slice(id_attr, rp->id, sizeof(rp->id));
                    copy_slice(pop_xml_child_text(p, "partType"), rp->part_type, sizeof(rp->part_type));
                    pop_str_t opt = { NULL, 0 };
                    if (pop_xml_get_attr(p, "optional", &opt)) {
                        rp->optional = pop_str_eq(opt, "true");
                    }
                    rp->is_graphic = pop_str_eq(pop_str_trim(pop_xml_child_text(p, "isGraphic")), "true");
                    PopAvatarJointId jid = POP_JOINT_BODY;
                    if (joint_from_str(pop_xml_child_text(p, "joint"), &jid)) {
                        rp->joint = jid;
                    }
                    out_rig->part_count++;
                }
                parsed_any = true;
            }
        } else if (pop_str_eq(fpath, "/springConfig.xml")) {
            const pop_xml_node_t *ss = pop_xml_find_child(f, "springSet");
            if (ss) {
                size_t sc = 0;
                for (const pop_xml_node_t *sd = ss->first_child; sd; sd = sd->next_sibling) {
                    if (!pop_str_eq(sd->tag, "springData") || sc >= POP_RIG_MAX_SPRINGS) {
                        continue;
                    }
                    PopAvatarJointId p_id = POP_JOINT_HEAD;
                    PopAvatarJointId l_id = POP_JOINT_NECK;
                    if (!joint_from_str(pop_xml_child_text(sd, "part"), &p_id) ||
                        !joint_from_str(pop_xml_child_text(sd, "leader"), &l_id)) {
                        continue;
                    }
                    PopSpringDef def;
                    memset(&def, 0, sizeof(def));
                    def.part = p_id;
                    def.leader = l_id;
                    pop_str_to_f32(pop_xml_child_text(sd, "offsetX"), &def.offset_x);
                    pop_str_to_f32(pop_xml_child_text(sd, "offsetY"), &def.offset_y);
                    pop_str_to_f32(pop_xml_child_text(sd, "spring"), &def.spring_k);
                    pop_str_to_f32(pop_xml_child_text(sd, "damp"), &def.damp);
                    def.rotate_by_leader = pop_str_eq(
                        pop_str_trim(pop_xml_child_text(sd, "rotateByLeader")), "true");
                    out_rig->springs[sc++] = def;
                }
                if (sc > 0) {
                    out_rig->spring_count = sc;
                    parsed_any = true;
                }
            }
        } else if (pop_str_eq(fpath, "/drawLimbConfig.xml")) {
            const pop_xml_node_t *ls = pop_xml_find_child(f, "limbSet");
            if (ls) {
                size_t lc = 0;
                for (const pop_xml_node_t *ld = ls->first_child; ld; ld = ld->next_sibling) {
                    if (!pop_str_eq(ld->tag, "drawLimbData") || lc >= POP_RIG_MAX_LIMBS) {
                        continue;
                    }
                    PopAvatarJointId p_id = POP_JOINT_ARM1;
                    PopAvatarJointId l_id = POP_JOINT_HAND1;
                    if (!joint_from_str(pop_xml_child_text(ld, "part"), &p_id) ||
                        !joint_from_str(pop_xml_child_text(ld, "leader"), &l_id)) {
                        continue;
                    }
                    PopLimbDef def;
                    memset(&def, 0, sizeof(def));
                    def.part = p_id;
                    def.leader = l_id;
                    def.line_width = 4.0f;
                    def.max_dist = 80.0f;
                    def.offset = -36.0f;
                    pop_str_to_f32(pop_xml_child_text(ld, "lineWidth"), &def.line_width);
                    pop_str_to_f32(pop_xml_child_text(ld, "maxDist"), &def.max_dist);
                    pop_str_to_f32(pop_xml_child_text(ld, "offset"), &def.offset);
                    def.bend_forward = pop_str_eq(
                        pop_str_trim(pop_xml_child_text(ld, "isBendForward")), "true");
                    out_rig->limbs[lc++] = def;
                }
                if (lc > 0) {
                    out_rig->limb_count = lc;
                    parsed_any = true;
                }
            }
        } else if (pop_str_eq(fpath, "/sizeDefault.xml")) {
            const pop_xml_node_t *sz = pop_xml_find_child(f, "size");
            if (sz) {
                float sc = 0.0f;
                if (pop_str_to_f32(pop_xml_child_text(sz, "scale"), &sc) && sc > 0.05f) {
                    out_rig->scale = sc;
                }
                const pop_xml_node_t *edges = pop_xml_find_child(sz, "edges");
                const pop_xml_node_t *edge = pop_xml_find_child(edges, "edge");
                if (edge) {
                    pop_str_t v = { NULL, 0 };
                    if (pop_xml_get_attr(edge, "top", &v))    pop_str_to_f32(v, &out_rig->edge_top);
                    if (pop_xml_get_attr(edge, "bottom", &v)) pop_str_to_f32(v, &out_rig->edge_bottom);
                    if (pop_xml_get_attr(edge, "left", &v))   pop_str_to_f32(v, &out_rig->edge_left);
                    if (pop_xml_get_attr(edge, "right", &v))  pop_str_to_f32(v, &out_rig->edge_right);
                }
                parsed_any = true;
            }
        }
    }

    return parsed_any;
}

static void init_default_pose_joints(PopJointTransform joints[POP_JOINT_COUNT]) {
    memset(joints, 0, sizeof(PopJointTransform) * POP_JOINT_COUNT);
    /* Exact baseline coordinates from stand.xml <Source> tags. */
    joints[POP_JOINT_BODY]  = (PopJointTransform){   8.65f,  -1.10f, 0.0f };
    joints[POP_JOINT_NECK]  = (PopJointTransform){  -1.70f, -42.80f, 0.0f };
    joints[POP_JOINT_ARM1]  = (PopJointTransform){  27.90f, -32.70f, 0.0f };
    joints[POP_JOINT_HAND1] = (PopJointTransform){  27.45f,  27.65f, 0.0f };
    joints[POP_JOINT_ARM2]  = (PopJointTransform){ -14.60f, -31.40f, 0.0f };
    joints[POP_JOINT_HAND2] = (PopJointTransform){ -14.55f,  30.75f, 0.0f };
    joints[POP_JOINT_LEG1]  = (PopJointTransform){  33.95f,  36.20f, 0.0f };
    joints[POP_JOINT_FOOT1] = (PopJointTransform){  44.35f, 103.25f, 0.0f };
    joints[POP_JOINT_LEG2]  = (PopJointTransform){ -15.45f,  31.25f, 0.0f };
    joints[POP_JOINT_FOOT2] = (PopJointTransform){  -6.65f,  99.85f, 0.0f };
}

void pop_anim_init_defaults(pop_arena_t *arena, PopAnimSet *out_set) {
    if (!out_set) {
        return;
    }
    memset(out_set, 0, sizeof(*out_set));
    if (!arena) {
        return;
    }

    PopJointTransform base[POP_JOINT_COUNT];
    init_default_pose_joints(base);

    static const PopAvatarJointId k_anim_joints[10] = {
        POP_JOINT_BODY, POP_JOINT_NECK,
        POP_JOINT_ARM1, POP_JOINT_HAND1,
        POP_JOINT_ARM2, POP_JOINT_HAND2,
        POP_JOINT_LEG1, POP_JOINT_FOOT1,
        POP_JOINT_LEG2, POP_JOINT_FOOT2
    };

    for (int c = 0; c < POP_ANIM_COUNT; c++) {
        PopAnimClip *clip = &out_set->clips[c];
        clip->duration = 1;
        clip->loop_start = 0;
        clip->fps = 31.0f;
        clip->loops = (c != POP_ANIM_JUMP);
        clip->track_count = 10;
        for (size_t t = 0; t < 10; t++) {
            clip->tracks[t].joint = k_anim_joints[t];
            clip->tracks[t].frame_count = 1;
            clip->tracks[t].frames = (PopJointTransform *)pop_arena_alloc(
                arena, sizeof(PopJointTransform), sizeof(float));
            if (clip->tracks[t].frames) {
                clip->tracks[t].frames[0] = base[k_anim_joints[t]];
            }
        }
        out_set->loaded[c] = true;
    }
}

static bool parse_animation_node(pop_arena_t *arena, const pop_xml_node_t *anim_node,
                                 bool loops, PopAnimClip *out_clip) {
    if (!arena || !anim_node || !out_clip) {
        return false;
    }
    memset(out_clip, 0, sizeof(*out_clip));
    out_clip->fps = 31.0f;
    out_clip->loops = loops;

    /* Read loop label frame index from <events>/<FrameData label="loop"/>. */
    const pop_xml_node_t *events = pop_xml_find_child(anim_node, "events");
    if (events) {
        for (const pop_xml_node_t *fd = events->first_child; fd; fd = fd->next_sibling) {
            if (!pop_str_eq(fd->tag, "FrameData")) {
                continue;
            }
            pop_str_t lbl = { NULL, 0 };
            if (pop_xml_get_attr(fd, "label", &lbl) && pop_str_eq(lbl, "loop")) {
                pop_str_t idx_s = { NULL, 0 };
                uint32_t idx = 0;
                if (pop_xml_get_attr(fd, "index", &idx_s) && pop_str_to_u32(idx_s, &idx)) {
                    out_clip->loop_start = (uint16_t)idx;
                }
            }
        }
    }

    const pop_xml_node_t *parts = pop_xml_find_child(anim_node, "parts");
    if (!parts) {
        return false;
    }

    for (const pop_xml_node_t *m = parts->first_child; m; m = m->next_sibling) {
        if (!pop_str_eq(m->tag, "Motion") || out_clip->track_count >= POP_ANIM_MAX_TRACKS) {
            continue;
        }
        pop_str_t dur_s = { NULL, 0 };
        uint32_t dur = 0;
        if (!pop_xml_get_attr(m, "duration", &dur_s) || !pop_str_to_u32(dur_s, &dur) || dur == 0 || dur > 512) {
            continue;
        }

        const pop_xml_node_t *src_wrap = pop_xml_find_child(m, "source");
        const pop_xml_node_t *src = pop_xml_find_child(src_wrap, "Source");
        if (!src) {
            continue;
        }

        pop_str_t inst = { NULL, 0 };
        PopAvatarJointId jid = POP_JOINT_BODY;
        if (!pop_xml_get_attr(src, "instanceName", &inst) || !joint_from_str(inst, &jid)) {
            continue;
        }

        float base_x = 0.0f;
        float base_y = 0.0f;
        float base_rot = 0.0f;
        float fps = 31.0f;
        pop_str_t av = { NULL, 0 };
        if (pop_xml_get_attr(src, "x", &av))         pop_str_to_f32(av, &base_x);
        if (pop_xml_get_attr(src, "y", &av))         pop_str_to_f32(av, &base_y);
        if (pop_xml_get_attr(src, "rotation", &av))  pop_str_to_f32(av, &base_rot);
        if (pop_xml_get_attr(src, "frameRate", &av)) pop_str_to_f32(av, &fps);
        if (fps > 1.0f && fps <= 120.0f) {
            out_clip->fps = fps;
        }

        PopJointTransform *frames = (PopJointTransform *)pop_arena_alloc(
            arena, dur * sizeof(PopJointTransform), sizeof(float));
        if (!frames) {
            return false;
        }

        /* Fill dense frames from sparse or dense <Keyframe> deltas. */
        float cur_dx = 0.0f;
        float cur_dy = 0.0f;
        float cur_drot = 0.0f;
        uint32_t last_idx = 0;
        bool has_any_kf = false;

        for (uint32_t i = 0; i < dur; i++) {
            frames[i].x = base_x;
            frames[i].y = base_y;
            frames[i].rot_deg = base_rot;
        }

        for (const pop_xml_node_t *kf = m->first_child; kf; kf = kf->next_sibling) {
            if (!pop_str_eq(kf->tag, "Keyframe")) {
                continue;
            }
            uint32_t kidx = 0;
            if (!pop_xml_get_attr(kf, "index", &av) || !pop_str_to_u32(av, &kidx) || kidx >= dur) {
                continue;
            }

            float next_dx = cur_dx;
            float next_dy = cur_dy;
            float next_drot = cur_drot;
            if (pop_xml_get_attr(kf, "x", &av))        pop_str_to_f32(av, &next_dx);
            if (pop_xml_get_attr(kf, "y", &av))        pop_str_to_f32(av, &next_dy);
            if (pop_xml_get_attr(kf, "rotation", &av)) pop_str_to_f32(av, &next_drot);

            if (has_any_kf && kidx > last_idx + 1) {
                float span = (float)(kidx - last_idx);
                for (uint32_t f = last_idx + 1; f < kidx; f++) {
                    float t = (float)(f - last_idx) / span;
                    frames[f].x = base_x + cur_dx + (next_dx - cur_dx) * t;
                    frames[f].y = base_y + cur_dy + (next_dy - cur_dy) * t;
                    frames[f].rot_deg = base_rot + cur_drot + (next_drot - cur_drot) * t;
                }
            }

            frames[kidx].x = base_x + next_dx;
            frames[kidx].y = base_y + next_dy;
            frames[kidx].rot_deg = base_rot + next_drot;

            cur_dx = next_dx;
            cur_dy = next_dy;
            cur_drot = next_drot;
            last_idx = kidx;
            has_any_kf = true;
        }

        if (has_any_kf && last_idx + 1 < dur) {
            for (uint32_t f = last_idx + 1; f < dur; f++) {
                frames[f] = frames[last_idx];
            }
        }

        PopAnimTrack *tr = &out_clip->tracks[out_clip->track_count++];
        tr->joint = jid;
        tr->frame_count = (uint16_t)dur;
        tr->frames = frames;
        if (dur > out_clip->duration) {
            out_clip->duration = (uint16_t)dur;
        }
    }

    if (out_clip->loop_start >= out_clip->duration) {
        out_clip->loop_start = 0;
    }
    return out_clip->track_count > 0 && out_clip->duration > 0;
}

bool pop_anim_parse_bundle(pop_arena_t *arena, const char *xml, size_t len, PopAnimSet *out_set) {
    if (!arena || !xml || len == 0 || !out_set) {
        return false;
    }

    pop_xml_doc_t doc;
    if (!pop_xml_parse(arena, xml, len, &doc) || !doc.root) {
        return false;
    }

    bool any = false;
    for (const pop_xml_node_t *f = doc.root->first_child; f; f = f->next_sibling) {
        if (!pop_str_eq(f->tag, "file")) {
            continue;
        }
        pop_str_t fpath = { NULL, 0 };
        if (!pop_xml_get_attr(f, "path", &fpath)) {
            continue;
        }

        PopAnimId target = POP_ANIM_COUNT;
        bool loops = true;
        if (pop_str_eq(fpath, "/stand.xml")) {
            target = POP_ANIM_STAND;
            loops = true;
        } else if (pop_str_eq(fpath, "/walk.xml")) {
            target = POP_ANIM_WALK;
            loops = true;
        } else if (pop_str_eq(fpath, "/jump.xml")) {
            target = POP_ANIM_JUMP;
            loops = false;
        } else {
            continue;
        }

        const pop_xml_node_t *anim_node = pop_xml_find_child(f, "Animation");
        if (anim_node && parse_animation_node(arena, anim_node, loops, &out_set->clips[target])) {
            out_set->loaded[target] = true;
            any = true;
        }
    }

    return any;
}

void pop_anim_sample(const PopRig *rig, const PopAnimSet *anims, PopAnimId anim_id,
                     float time_sec, PopAnimPose *out_pose) {
    if (!out_pose) {
        return;
    }
    init_default_pose_joints(out_pose->joints);

    if (anims && anim_id < POP_ANIM_COUNT && anims->loaded[anim_id]) {
        const PopAnimClip *clip = &anims->clips[anim_id];
        if (clip->duration > 0) {
            float fps = clip->fps > 1.0f ? clip->fps : 31.0f;
            float fpos = (time_sec > 0.0f ? time_sec : 0.0f) * fps;
            uint16_t i0 = 0;
            uint16_t i1 = 0;
            float frac = 0.0f;

            if (clip->duration == 1) {
                i0 = 0;
                i1 = 0;
                frac = 0.0f;
            } else if (clip->loops) {
                uint16_t ls = clip->loop_start < clip->duration ? clip->loop_start : 0;
                uint16_t span = (uint16_t)(clip->duration - ls);
                if (span == 0) span = 1;
                float wrapped = fmodf(fpos, (float)span);
                if (wrapped < 0.0f) wrapped += (float)span;
                uint16_t rel = (uint16_t)wrapped;
                frac = wrapped - (float)rel;
                i0 = (uint16_t)(ls + rel);
                i1 = (uint16_t)(ls + ((rel + 1u) % span));
            } else {
                float max_f = (float)(clip->duration - 1u);
                if (fpos >= max_f) {
                    i0 = (uint16_t)(clip->duration - 1u);
                    i1 = i0;
                    frac = 0.0f;
                } else {
                    i0 = (uint16_t)fpos;
                    i1 = (uint16_t)(i0 + 1u);
                    frac = fpos - (float)i0;
                }
            }

            for (size_t t = 0; t < clip->track_count; t++) {
                const PopAnimTrack *tr = &clip->tracks[t];
                if (!tr->frames || tr->frame_count == 0 || tr->joint >= POP_JOINT_COUNT) {
                    continue;
                }
                uint16_t a_idx = i0 < tr->frame_count ? i0 : (uint16_t)(tr->frame_count - 1u);
                uint16_t b_idx = i1 < tr->frame_count ? i1 : (uint16_t)(tr->frame_count - 1u);
                const PopJointTransform *a = &tr->frames[a_idx];
                const PopJointTransform *b = &tr->frames[b_idx];
                PopJointTransform *dst = &out_pose->joints[tr->joint];
                dst->x = a->x + (b->x - a->x) * frac;
                dst->y = a->y + (b->y - a->y) * frac;
                dst->rot_deg = a->rot_deg + (b->rot_deg - a->rot_deg) * frac;
            }
        }
    }

    /* Apply springConfig.xml child joint offsets (matches Poptropica SpringSystem). */
    if (rig) {
        for (size_t i = 0; i < rig->spring_count; i++) {
            const PopSpringDef *sp = &rig->springs[i];
            if (sp->part >= POP_JOINT_COUNT || sp->leader >= POP_JOINT_COUNT) {
                continue;
            }
            const PopJointTransform *L = &out_pose->joints[sp->leader];
            PopJointTransform *P = &out_pose->joints[sp->part];
            P->x = L->x + sp->offset_x;
            P->y = L->y + sp->offset_y;
            P->rot_deg = sp->rotate_by_leader ? L->rot_deg : 0.0f;
        }
    }
}

void pop_avatar_look_init_defaults(PopAvatarLook *out_look) {
    if (!out_look) {
        return;
    }
    memset(out_look, 0, sizeof(*out_look));
    copy_cstr("Poptropican", out_look->id, sizeof(out_look->id));
    out_look->skin_color = 0xFFCC66u;
    out_look->hair_color = 0x7C5E23u;
    copy_cstr("male", out_look->gender, sizeof(out_look->gender));
    copy_cstr("squint", out_look->eye_state, sizeof(out_look->eye_state));

    copy_cstr("headskin", out_look->parts[POP_SLOT_HEADSKIN], sizeof(out_look->parts[0]));
    copy_cstr("bodyskin", out_look->parts[POP_SLOT_BODYSKIN], sizeof(out_look->parts[0]));
    copy_cstr("eyes",     out_look->parts[POP_SLOT_EYES],     sizeof(out_look->parts[0]));
    copy_cstr("hand",     out_look->parts[POP_SLOT_HAND],     sizeof(out_look->parts[0]));
    copy_cstr("foot",     out_look->parts[POP_SLOT_FOOT],     sizeof(out_look->parts[0]));
    copy_cstr("1",        out_look->parts[POP_SLOT_MOUTH],    sizeof(out_look->parts[0]));
    copy_cstr("1",        out_look->parts[POP_SLOT_HAIR],     sizeof(out_look->parts[0]));
    copy_cstr("2",        out_look->parts[POP_SLOT_SHIRT],    sizeof(out_look->parts[0]));
    copy_cstr("2",        out_look->parts[POP_SLOT_PANTS],    sizeof(out_look->parts[0]));
}

static void set_part_if_present(const pop_xml_node_t *skin_node, const char *tag,
                                PopAvatarLook *look, PopPartSlot slot) {
    const pop_xml_node_t *ch = pop_xml_find_child(skin_node, tag);
    if (!ch) {
        return;
    }
    pop_str_t val = pop_str_trim(ch->text);
    if (val.len == 0) {
        /* Keep default eyes/mouth when npcs.xml has blank <eyes></eyes> or <mouth></mouth>. */
        if (slot != POP_SLOT_EYES && slot != POP_SLOT_MOUTH) {
            look->parts[slot][0] = '\0';
        }
        return;
    }
    if (pop_str_eq(val, "empty") || pop_str_eq(val, "none") ||
        (slot == POP_SLOT_HAIR && ascii_ieq_n(val.data, val.len, "bald"))) {
        look->parts[slot][0] = '\0';
        return;
    }
    copy_slice(val, look->parts[slot], sizeof(look->parts[slot]));
}

void pop_avatar_parse_skin_node(const pop_xml_node_t *skin_node, PopAvatarLook *out_look) {
    if (!skin_node || !out_look) {
        return;
    }

    uint32_t col = 0;
    if (pop_str_to_u32(pop_xml_child_text(skin_node, "skinColor"), &col) && col != 0u) {
        out_look->skin_color = col & 0xFFFFFFu;
    }
    if (pop_str_to_u32(pop_xml_child_text(skin_node, "hairColor"), &col)) {
        out_look->hair_color = col & 0xFFFFFFu;
    }

    pop_str_t g = pop_str_trim(pop_xml_child_text(skin_node, "gender"));
    if (g.len > 0) {
        copy_slice(g, out_look->gender, sizeof(out_look->gender));
    }

    pop_str_t es = pop_str_trim(pop_xml_child_text(skin_node, "eyeState"));
    if (es.len == 0) {
        es = pop_str_trim(pop_xml_child_text(skin_node, "eyesState"));
    }
    if (es.len > 0) {
        char raw_es[32];
        copy_slice(es, raw_es, sizeof(raw_es));
        if (!normalize_eye_state_cstr(raw_es, out_look->eye_state, sizeof(out_look->eye_state))) {
            copy_cstr(raw_es, out_look->eye_state, sizeof(out_look->eye_state));
        }
    }

    const pop_xml_node_t *eyes_node = pop_xml_find_child(skin_node, "eyes");
    if (eyes_node) {
        pop_str_t ev = pop_str_trim(eyes_node->text);
        if (ev.len > 0) {
            char raw_ev[48];
            copy_slice(ev, raw_ev, sizeof(raw_ev));
            if (normalize_eye_state_cstr(raw_ev, out_look->eye_state, sizeof(out_look->eye_state))) {
                if (!out_look->parts[POP_SLOT_EYES][0]) {
                    copy_cstr("eyes", out_look->parts[POP_SLOT_EYES], sizeof(out_look->parts[0]));
                }
            } else {
                set_part_if_present(skin_node, "eyes", out_look, POP_SLOT_EYES);
            }
        }
    }
    set_part_if_present(skin_node, "mouth",     out_look, POP_SLOT_MOUTH);
    set_part_if_present(skin_node, "marks",     out_look, POP_SLOT_MARKS);
    set_part_if_present(skin_node, "facial",    out_look, POP_SLOT_FACIAL);
    set_part_if_present(skin_node, "hair",      out_look, POP_SLOT_HAIR);
    set_part_if_present(skin_node, "shirt",     out_look, POP_SLOT_SHIRT);
    set_part_if_present(skin_node, "pants",     out_look, POP_SLOT_PANTS);
    set_part_if_present(skin_node, "overshirt", out_look, POP_SLOT_OVERSHIRT);
    set_part_if_present(skin_node, "overpants", out_look, POP_SLOT_OVERPANTS);
    set_part_if_present(skin_node, "pack",      out_look, POP_SLOT_PACK);
    set_part_if_present(skin_node, "item",      out_look, POP_SLOT_ITEM);
    set_part_if_present(skin_node, "item2",     out_look, POP_SLOT_ITEM2);
}

static size_t parse_npcs_element(const pop_xml_node_t *npcs_node,
                                 PopAvatarLook *out_looks, size_t max_looks) {
    size_t count = 0;
    if (!npcs_node || !out_looks || max_looks == 0) {
        return 0;
    }
    for (const pop_xml_node_t *ch = npcs_node->first_child; ch && count < max_looks; ch = ch->next_sibling) {
        if (!pop_str_eq(ch->tag, "npc")) {
            continue;
        }
        PopAvatarLook *L = &out_looks[count];
        pop_avatar_look_init_defaults(L);
        pop_str_t id_attr = { NULL, 0 };
        if (pop_xml_get_attr(ch, "id", &id_attr) && id_attr.len > 0) {
            copy_slice(id_attr, L->id, sizeof(L->id));
        }
        const pop_xml_node_t *skin = pop_xml_find_child(ch, "skin");
        if (skin) {
            pop_avatar_parse_skin_node(skin, L);
        }
        count++;
    }
    return count;
}

size_t pop_avatar_parse_npcs_xml(pop_arena_t *arena, const char *xml, size_t len,
                                 PopAvatarLook *out_looks, size_t max_looks) {
    if (!arena || !xml || len == 0 || !out_looks || max_looks == 0) {
        return 0;
    }
    pop_xml_doc_t doc;
    if (!pop_xml_parse(arena, xml, len, &doc) || !doc.root) {
        return 0;
    }

    if (pop_str_eq(doc.root->tag, "npcs")) {
        return parse_npcs_element(doc.root, out_looks, max_looks);
    }
    if (pop_str_eq(doc.root->tag, "merged")) {
        for (const pop_xml_node_t *f = doc.root->first_child; f; f = f->next_sibling) {
            if (!pop_str_eq(f->tag, "file")) {
                continue;
            }
            pop_str_t fpath = { NULL, 0 };
            if (pop_xml_get_attr(f, "path", &fpath) && pop_str_eq(fpath, "/npcs.xml")) {
                const pop_xml_node_t *npcs = pop_xml_find_child(f, "npcs");
                if (npcs) {
                    return parse_npcs_element(npcs, out_looks, max_looks);
                }
            }
        }
    }
    return 0;
}

bool pop_avatar_parse_look_string(const char *look_str, PopAvatarLook *out_look) {
    if (!look_str || !look_str[0] || !out_look) {
        return false;
    }
    pop_avatar_look_init_defaults(out_look);

    /*
     * Standard Poptropica comma-separated look format:
     * 0:gender, 1:skinColor, 2:hairColor, 3:lineColor, 4:eyelids, 5:eyes,
     * 6:marks, 7:pants, 8:lineWidth, 9:shirt, 10:hair, 11:mouth, 12:item,
     * 13:pack, 14:facial, 15:overshirt, 16:overpants
     */
    const char *p = look_str;
    int idx = 0;
    while (*p && idx < 17) {
        const char *comma = strchr(p, ',');
        size_t slen = comma ? (size_t)(comma - p) : strlen(p);
        pop_str_t tok = pop_str_trim((pop_str_t){ p, slen });
        bool empty = (tok.len == 0 || pop_str_eq(tok, "empty") || pop_str_eq(tok, "none"));
        uint32_t uval = 0;

        switch (idx) {
            case 0:
                if (pop_str_eq(tok, "0") || pop_str_eq(tok, "female")) {
                    copy_cstr("female", out_look->gender, sizeof(out_look->gender));
                } else {
                    copy_cstr("male", out_look->gender, sizeof(out_look->gender));
                }
                break;
            case 1:
                if (pop_str_to_u32(tok, &uval) && uval != 0u) out_look->skin_color = uval & 0xFFFFFFu;
                break;
            case 2:
                if (pop_str_to_u32(tok, &uval)) out_look->hair_color = uval & 0xFFFFFFu;
                break;
            case 5:
                if (!empty) {
                    if (pop_str_eq(tok, "eyes") || pop_str_eq(tok, "zombie") ||
                        pop_str_eq(tok, "drone") || pop_str_eq(tok, "eyes_omegon") ||
                        pop_str_eq(tok, "hypnotized")) {
                        copy_slice(tok, out_look->parts[POP_SLOT_EYES], sizeof(out_look->parts[0]));
                    } else {
                        char raw_es[32];
                        copy_slice(tok, raw_es, sizeof(raw_es));
                        if (!normalize_eye_state_cstr(raw_es, out_look->eye_state, sizeof(out_look->eye_state))) {
                            copy_cstr(raw_es, out_look->eye_state, sizeof(out_look->eye_state));
                        }
                    }
                }
                break;
            case 6:
                if (empty) out_look->parts[POP_SLOT_MARKS][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_MARKS], sizeof(out_look->parts[0]));
                break;
            case 7:
                if (empty) out_look->parts[POP_SLOT_PANTS][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_PANTS], sizeof(out_look->parts[0]));
                break;
            case 9:
                if (empty) out_look->parts[POP_SLOT_SHIRT][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_SHIRT], sizeof(out_look->parts[0]));
                break;
            case 10:
                if (empty || ascii_ieq_n(tok.data, tok.len, "bald")) out_look->parts[POP_SLOT_HAIR][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_HAIR], sizeof(out_look->parts[0]));
                break;
            case 11:
                if (!empty) copy_slice(tok, out_look->parts[POP_SLOT_MOUTH], sizeof(out_look->parts[0]));
                break;
            case 12:
                if (empty) out_look->parts[POP_SLOT_ITEM][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_ITEM], sizeof(out_look->parts[0]));
                break;
            case 13:
                if (empty) out_look->parts[POP_SLOT_PACK][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_PACK], sizeof(out_look->parts[0]));
                break;
            case 14:
                if (empty) out_look->parts[POP_SLOT_FACIAL][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_FACIAL], sizeof(out_look->parts[0]));
                break;
            case 15:
                if (empty) out_look->parts[POP_SLOT_OVERSHIRT][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_OVERSHIRT], sizeof(out_look->parts[0]));
                break;
            case 16:
                if (empty) out_look->parts[POP_SLOT_OVERPANTS][0] = '\0';
                else copy_slice(tok, out_look->parts[POP_SLOT_OVERPANTS], sizeof(out_look->parts[0]));
                break;
            default:
                break;
        }
        if (!comma) break;
        p = comma + 1;
        idx++;
    }
    return idx >= 3;
}

static const PopLimbDef *find_limb(const PopRig *rig, PopAvatarJointId part_joint) {
    if (!rig) return NULL;
    for (size_t i = 0; i < rig->limb_count; i++) {
        if (rig->limbs[i].part == part_joint) {
            return &rig->limbs[i];
        }
    }
    return NULL;
}

static void emit_limb_cmd(const PopRig *rig, const PopAnimPose *pose,
                          PopAvatarJointId part_joint, PopAvatarJointId leader_joint,
                          uint32_t skin_rgb,
                          PopAvatarDrawCmd *out_cmds, size_t *io_count, size_t max_cmds) {
    if (*io_count >= max_cmds) {
        return;
    }
    const PopLimbDef *def = find_limb(rig, part_joint);
    float max_dist = def && def->max_dist > 1.0f ? def->max_dist : 80.0f;
    float offset = def ? def->offset : -36.0f;
    float lw = def && def->line_width > 0.5f ? def->line_width : 4.0f;
    bool bend_fwd = def ? def->bend_forward : (part_joint == POP_JOINT_LEG1 || part_joint == POP_JOINT_LEG2);

    const PopJointTransform *p0 = &pose->joints[part_joint];
    const PopJointTransform *p1 = &pose->joints[leader_joint];
    float dx = p1->x - p0->x;
    float dy = p1->y - p0->y;
    float dist = sqrtf(dx * dx + dy * dy);

    /* Exact Poptropica DrawLimbSystem quadratic Bezier control point from shoulder/hip. */
    float cx = (p0->x + p1->x) * 0.5f;
    float cy = (p0->y + p1->y) * 0.5f;
    if (dist > 0.001f) {
        float angle = atan2f(dy, dx) + POP_PI;
        if (dist < max_dist) {
            float bend = (POP_PI * 0.5f) * ((max_dist - dist) / max_dist);
            angle += bend_fwd ? bend : -bend;
        }
        cx = p0->x + offset * cosf(angle);
        cy = p0->y + offset * sinf(angle);
    }

    PopAvatarDrawCmd *cmd = &out_cmds[(*io_count)++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->kind = POP_DRAW_LIMB;
    cmd->joint = part_joint;
    cmd->tint_mode = POP_TINT_SKIN;
    cmd->tint_rgb = skin_rgb & 0xFFFFFFu;
    cmd->outline_rgb = darken_rgb(skin_rgb, 0.55f);
    cmd->x0 = p0->x;
    cmd->y0 = p0->y;
    cmd->cx = cx;
    cmd->cy = cy;
    cmd->x1 = p1->x;
    cmd->y1 = p1->y;
    /* Rig-space stroke thickness from drawLimbConfig.xml (default 4.0). */
    cmd->line_width = lw;
}

static void emit_part_cmd(const PopAnimPose *pose, const PopAvatarLook *look,
                          PopPartSlot slot, PopAvatarJointId joint, PopTintMode tint,
                          PopAvatarDrawCmd *out_cmds, size_t *io_count, size_t max_cmds) {
    if (*io_count >= max_cmds || !look || slot >= POP_SLOT_COUNT) {
        return;
    }
    const char *pname = look->parts[slot];
    if (!pname[0] ||
        ascii_ieq_n(pname, strlen(pname), "empty") ||
        ascii_ieq_n(pname, strlen(pname), "none") ||
        (slot == POP_SLOT_HAIR && ascii_ieq_n(pname, strlen(pname), "bald"))) {
        return;
    }
    if (slot == POP_SLOT_EYES && normalize_eye_state_cstr(pname, NULL, 0)) {
        pname = "eyes";
    }

    const PopJointTransform *jt = &pose->joints[joint];
    PopAvatarDrawCmd *cmd = &out_cmds[(*io_count)++];
    memset(cmd, 0, sizeof(*cmd));
    cmd->kind = POP_DRAW_PART;
    cmd->slot = slot;
    cmd->joint = joint;
    cmd->tint_mode = tint;
    if (tint == POP_TINT_SKIN) {
        cmd->tint_rgb = look->skin_color & 0xFFFFFFu;
    } else if (tint == POP_TINT_HAIR) {
        cmd->tint_rgb = look->hair_color & 0xFFFFFFu;
    }
    cmd->x = jt->x;
    cmd->y = jt->y;
    cmd->rot_deg = jt->rot_deg;
    copy_cstr(pname, cmd->part_name, sizeof(cmd->part_name));
}

size_t pop_avatar_emit_draw_order(const PopRig *rig, const PopAnimPose *pose,
                                  const PopAvatarLook *look,
                                  PopAvatarDrawCmd *out_cmds, size_t max_cmds) {
    if (!rig || !pose || !look || !out_cmds || max_cmds == 0) {
        return 0;
    }
    size_t n = 0;

    /* Exact Poptropica human.bundle.xml /rigDefault.xml z-order: */
    /* 1. Off-hand item2, back arm (arm2 -> hand2), pack, hair. */
    emit_part_cmd(pose, look, POP_SLOT_ITEM2, POP_JOINT_ITEM2, POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_limb_cmd(rig, pose, POP_JOINT_ARM2, POP_JOINT_HAND2, look->skin_color, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_HAND, POP_JOINT_HAND2, POP_TINT_SKIN, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_PACK, POP_JOINT_PACK,  POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_HAIR, POP_JOINT_HAIR,  POP_TINT_HAIR, out_cmds, &n, max_cmds);

    /* 2. Back leg (leg2 -> foot2) and front leg (leg1 -> foot1) under torso/pants. */
    emit_limb_cmd(rig, pose, POP_JOINT_LEG2, POP_JOINT_FOOT2, look->skin_color, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_FOOT, POP_JOINT_FOOT2, POP_TINT_SKIN, out_cmds, &n, max_cmds);
    emit_limb_cmd(rig, pose, POP_JOINT_LEG1, POP_JOINT_FOOT1, look->skin_color, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_FOOT, POP_JOINT_FOOT1, POP_TINT_SKIN, out_cmds, &n, max_cmds);

    /* 3. bodySkin + pants + shirt + overpants + overshirt on body joint. */
    emit_part_cmd(pose, look, POP_SLOT_BODYSKIN,  POP_JOINT_BODY, POP_TINT_SKIN, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_PANTS,     POP_JOINT_BODY, POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_SHIRT,     POP_JOINT_BODY, POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_OVERPANTS, POP_JOINT_BODY, POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_OVERSHIRT, POP_JOINT_BODY, POP_TINT_NONE, out_cmds, &n, max_cmds);

    /* 4. headSkin -> marks -> eyes -> mouth -> facial on head joint (eyes/mouth untinted). */
    emit_part_cmd(pose, look, POP_SLOT_HEADSKIN, POP_JOINT_HEAD, POP_TINT_SKIN, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_MARKS,    POP_JOINT_HEAD, POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_EYES,     POP_JOINT_HEAD, POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_MOUTH,    POP_JOINT_HEAD, POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_FACIAL,   POP_JOINT_HEAD, POP_TINT_NONE, out_cmds, &n, max_cmds);

    /* 5. Front item, front arm (arm1 -> hand1) + hand1 on top. */
    emit_part_cmd(pose, look, POP_SLOT_ITEM, POP_JOINT_ITEM,  POP_TINT_NONE, out_cmds, &n, max_cmds);
    emit_limb_cmd(rig, pose, POP_JOINT_ARM1, POP_JOINT_HAND1, look->skin_color, out_cmds, &n, max_cmds);
    emit_part_cmd(pose, look, POP_SLOT_HAND, POP_JOINT_HAND1, POP_TINT_SKIN, out_cmds, &n, max_cmds);

    return n;
}
