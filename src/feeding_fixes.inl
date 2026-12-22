// Engine Fixes and Tweaks for Vampire: The Masquerade - Bloodlines.
// Copyright (c) 2026 bigbannng. GPL-3.0-only with additional terms: see LICENSE and NOTICE.
// Fixes for three vanilla feeding scene bugs:
//
// 1. Stiff upright victim NPC during feeding (vampire.dll + client.dll):
//    - CAI_BaseNPCTroika::EnterGrappleState (vampire.dll+0x2B5C00) calls ClearSchedule() but never
//      clears m_pNavigator's active movement goal (CAI_Navigator::ClearGoal, +0x2EE270) or active
//      gesture overlays (m_AnimOverlay at +0x734). On the very next 0.1s AI tick,
//      CAI_BaseNPCTroika::NPCThink skips RunAI for grapple victims (m_GrappleRole == 1) but still
//      unconditionally calls CAI_BaseNPC::PerformMovement (+0x26C120) -> m_pNavigator->Move(),
//      which calls SetActivity(ACT_WALK / ACT_IDLE) and immediately overwrites the victim's feeding
//      sequence back to standing idle.
//    - CAI_BaseNPCTroika::SetDisposition (+0x2C0F70) also overwrites m_nSequence directly without
//      checking whether the NPC is currently a grapple victim, and SetGrappleActivity (+0x32A100)
//      never updates the victim's m_nIdealSequence (+0x5CCC) / m_IdealTranslatedActivity (+0xFF4).
//    - On the client, C_BaseCombatCharacter::GetInterpolatedCycle (client.dll+0x99E20) only syncs
//      the victim to m_hGrappleAnimDriver when attacker and victim durations match within 1e-7s;
//      for mismatched pairs (e.g. male/female back_idle 5.0s vs 5.5s, front_release 2.4s vs 2.233s),
//      it computes floor((driver_dur / victim_dur) * driver_cycle), discards the result (fstp st),
//      and falls back to C_BaseAnimating::GetInterpolatedCycle.
//    - In addition, other server AI/animation paths call CBaseAnimating::ResetSequence (+0x260A50)
//      and CAI_BaseNPC::SetActivity (+0x272400) mid-feed (snapping the victim back to standing
//      idle milliseconds into feed_loop). Blocking non-grapple ResetSequence/SetActivity calls
//      while an NPC is an active grapple victim (until LeaveGrappleState clears m_GrappleRole)
//      keeps the victim locked in the feeding animation for the entire sequence.
//
// 2. Invisible nearby walls during feeding (engine.dll + client.dll):
//    - When g_bFeedSpotlightActive (engine.dll+0x1306604) is set, R_RecursiveWorldNode (+0x80F60)
//      culls any BSP node above player eye Z (+0x80FDA) and skips ANY world surface that has even a
//      single vertex above player eye Z (+0x811C9..+0x8127E). Because walls rise from floor to
//      ceiling, every wall around the player disappears, leaving black foundation cutouts on the
//      floor. Likewise CViewRender::SetupFeedingModelRender (client.dll+0x192AA0) hides every tall
//      entity regardless of whether it actually blocks the camera.
//    - Replacing the blanket Z-height cull with camera-to-player sightline occlusion culling keeps
//      side and back walls/props visible and lit by the spotlight while still hiding ceilings and
//      front walls that actually sit between the feeding camera and the player/victim.
//
// 3. Both player and victim invisible during feeding (engine.dll):
//    - DrawFeedingView builds PVS from player eye position, then renders from the unclipped feeding
//      camera. When that camera orbits into solid space (g_bViewerInSolidSpace, engine.dll+0x1198874)
//      or across an areaportal into another BSP area, R_SetupAreaBits skips updating g_AreaFrustums
//      or clips them to another area. BuildWorldLists bypasses portal culling for world geometry
//      when g_bFeedSpotlightActive != 0 (so the floor and spotlight still draw), but
//      CEngineClient::IsBoxVisible_Area (engine.dll+0x1BA50, called by r_portaltestents) still
//      tests entities against the stale/clipped g_AreaFrustums[area], culling both player and NPC.
//    - Falling back to the main view frustum (engine.dll+0xA6CF48) during feeding or when the
//      viewer is in solid space guarantees the player and victim always render whenever in view.

namespace feeding_fixes { // needs code_check.h

// --- Pure geometry & animation helpers ---

inline float sync_grapple_cycle(float driver_cycle, float driver_dur, float victim_dur, bool looping, float fallback_cycle) {
    if (!std::isfinite(driver_cycle) || !std::isfinite(driver_dur) || !std::isfinite(victim_dur)) return fallback_cycle;
    if (!(driver_dur > 0.0f) || !(victim_dur > 0.0f)) return fallback_cycle;
    if (std::fabs(victim_dur - driver_dur) <= 1.0e-4f) {
        if (looping) {
            const float wrapped = driver_cycle - std::floor(driver_cycle);
            return wrapped < 0.0f ? wrapped + 1.0f : wrapped;
        }
        if (driver_cycle < 0.0f) return 0.0f;
        if (driver_cycle > 0.999f) return 0.999f;
        return driver_cycle;
    }
    const float scaled = (driver_dur / victim_dur) * driver_cycle;
    if (looping) {
        const float wrapped = scaled - std::floor(scaled);
        return wrapped < 0.0f ? wrapped + 1.0f : wrapped;
    }
    if (scaled < 0.0f) return 0.0f;
    if (scaled > 0.999f) return 0.999f;
    return scaled;
}

inline bool segment_hits_expanded_aabb(const float a[3], const float b[3],
                                       const float mins[3], const float maxs[3],
                                       float pad_xy, float pad_z, float t_max) {
    float t0 = 0.0f;
    float t1 = t_max;
    const float pads[3] = {pad_xy, pad_xy, pad_z};
    for (int axis = 0; axis < 3; ++axis) {
        const float lo = mins[axis] - pads[axis];
        const float hi = maxs[axis] + pads[axis];
        const float d = b[axis] - a[axis];
        if (std::fabs(d) < 1.0e-6f) {
            if (a[axis] < lo || a[axis] > hi) return false;
            continue;
        }
        float inv = 1.0f / d;
        float enter = (lo - a[axis]) * inv;
        float exit = (hi - a[axis]) * inv;
        if (enter > exit) {
            const float tmp = enter;
            enter = exit;
            exit = tmp;
        }
        if (enter > t0) t0 = enter;
        if (exit < t1) t1 = exit;
        if (t0 > t1) return false;
    }
    return t1 >= 0.0f && t0 <= t_max;
}

// Returns true only if a world surface actually occludes the overhead feeding camera's view of
// the player/victim pair (e.g. ceiling/upper-floor slab above the player, or front wall/partition
// separating the camera from the player). Floors and side/back walls stay visible.
inline bool feed_surface_occludes_view(const float cam[3], const float player_eye[3],
                                       const float normal[3], float plane_dist,
                                       const float surf_mins[3], const float surf_maxs[3]) {
    const float d_cam = cam[0] * normal[0] + cam[1] * normal[1] + cam[2] * normal[2] - plane_dist;
    // Back-facing or coplanar surfaces do not block the camera from the front.
    if (d_cam <= 0.5f) return false;

    const float p_low[3] = {player_eye[0], player_eye[1], player_eye[2] - 34.0f};
    const float d_eye = player_eye[0] * normal[0] + player_eye[1] * normal[1] + player_eye[2] * normal[2] - plane_dist;
    const float d_low = p_low[0] * normal[0] + p_low[1] * normal[1] + p_low[2] * normal[2] - plane_dist;

    // If the player (both eye and chest/hips) is on the same side of the plane as the camera,
    // this surface is a floor, side wall, or back wall behind the player — keep it visible.
    if (d_eye >= -1.0f && d_low >= -1.0f) return false;

    // Upward-facing slab completely above the player's head (upper story floor / roof cap) while
    // the feeding camera is above it: always cull so the overhead camera sees cleanly into the room.
    if (normal[2] > 0.65f && surf_mins[2] > player_eye[2] + 6.0f && cam[2] > surf_mins[2]) {
        return true;
    }

    // Otherwise, the surface plane separates camera and player. Cull only if the surface's bounds
    // actually intersect a generous sightline corridor from camera to player/victim (so walls in
    // adjacent hallways off to the side are not accidentally culled).
    if (d_eye < -1.0f) {
        const float denom = d_cam - d_eye;
        if (denom > 1.0e-4f) {
            const float t = d_cam / denom;
            if (t > 0.0f && t < 1.0f) {
                const float ix = cam[0] + t * (player_eye[0] - cam[0]);
                const float iy = cam[1] + t * (player_eye[1] - cam[1]);
                const float iz = cam[2] + t * (player_eye[2] - cam[2]);
                if (ix >= surf_mins[0] - 48.0f && ix <= surf_maxs[0] + 48.0f &&
                    iy >= surf_mins[1] - 48.0f && iy <= surf_maxs[1] + 48.0f &&
                    iz >= surf_mins[2] - 40.0f && iz <= surf_maxs[2] + 40.0f) {
                    return true;
                }
            }
        }
    }
    if (d_low < -1.0f) {
        const float denom = d_cam - d_low;
        if (denom > 1.0e-4f) {
            const float t = d_cam / denom;
            if (t > 0.0f && t < 1.0f) {
                const float ix = cam[0] + t * (p_low[0] - cam[0]);
                const float iy = cam[1] + t * (p_low[1] - cam[1]);
                const float iz = cam[2] + t * (p_low[2] - cam[2]);
                if (ix >= surf_mins[0] - 48.0f && ix <= surf_maxs[0] + 48.0f &&
                    iy >= surf_mins[1] - 48.0f && iy <= surf_maxs[1] + 48.0f &&
                    iz >= surf_mins[2] - 40.0f && iz <= surf_maxs[2] + 40.0f) {
                    return true;
                }
            }
        }
    }
    return false;
}

// Returns true only if a non-participant entity's bounding box blocks the feeding camera's sightline
// to the player/victim (or overhangs right above them below the camera).
inline bool feed_entity_occludes_view(const float cam[3], const float player_eye[3],
                                      const float ent_mins[3], const float ent_maxs[3]) {
    const float p_mid[3] = {player_eye[0], player_eye[1], player_eye[2] - 24.0f};
    if (segment_hits_expanded_aabb(cam, player_eye, ent_mins, ent_maxs, 22.0f, 18.0f, 0.96f)) return true;
    if (segment_hits_expanded_aabb(cam, p_mid, ent_mins, ent_maxs, 22.0f, 18.0f, 0.96f)) return true;
    return false;
}

// ============================================================================================
// World-process fixes (vampire.dll) — Bug 1a: stiff upright victim NPC during feeding
// ============================================================================================
std::uintptr_t feed_server = 0;

using EnterGrappleStateFn = char (__thiscall*)(void*, void*, int, int, int, const float*, float, char);
using PerformMovementFn = int (__thiscall*)(void*, float, int);
using SetDispositionFn = int (__thiscall*)(void*, const char*, int);
using SetGrappleActivityFn = int (__thiscall*)(void*, int);
using ResetSequenceFn = int (__thiscall*)(void*, int);
using SetActivityFn = int (__thiscall*)(void*, int, int, int);
using NavigatorClearGoalFn = char (__thiscall*)(void*);

EnterGrappleStateFn orig_enter_grapple = nullptr;
PerformMovementFn orig_perform_movement = nullptr;
SetDispositionFn orig_set_disposition = nullptr;
SetGrappleActivityFn orig_set_grapple_activity = nullptr;
ResetSequenceFn orig_reset_sequence = nullptr;
SetActivityFn orig_set_activity = nullptr;
NavigatorClearGoalFn nav_clear_goal = nullptr;
bool in_set_grapple_activity = false;

inline void* resolve_server_ehandle(std::uint32_t handle) {
    if (!feed_server || handle == 0xffffffffu) return nullptr;
    const auto list = *reinterpret_cast<const std::uint32_t* const*>(feed_server + 0x566458);
    if (!list) return nullptr;
    const auto entry = list + 3 * (handle & 0x1fffu);
    return entry[2] == (handle >> 13) ? reinterpret_cast<void*>(entry[1]) : nullptr;
}

inline bool is_server_npc(const void* entity) {
    if (!entity) return false;
    // CBaseEntity::CBaseEntity zeroes dword[37..42] (+0x94..+0xA8); CAI_BaseNPC's ctor sets
    // dword[37] (+0x94) = this (cached CAI_BaseNPC*). Guarding on this before reading
    // CBaseCombatCharacter/CAI_BaseNPC fields prevents out-of-bounds reads on smaller
    // CBaseAnimating entities (e.g. prop_dynamic, sizeof == 2012 < 0x153C) in ResetSequence.
    const auto words = static_cast<const std::uint32_t*>(entity);
    return words[37] == reinterpret_cast<std::uintptr_t>(entity);
}

inline bool is_server_grapple_victim(const void* entity) {
    if (!is_server_npc(entity) || !feed_server) return false;
    const auto words = static_cast<const std::uint32_t*>(entity);
    if (words[1359] != 1u) return false; // m_GrappleRole (+0x153C) == 1 (victim)
    return resolve_server_ehandle(words[1358]) != nullptr; // m_GrapplePartner (+0x1538) valid
}

bool live_victim_animation = true;
bool live_wall_culling = true;
bool live_visibility_fix = true;
bool world_installed = false;
bool screen_victim_installed = false;
bool screen_wall_installed = false;
bool screen_vis_installed = false;

inline void clear_server_overlays(void* entity) {
    if (!entity) return;
    // CBaseAnimatingOverlay::m_AnimOverlay: 4 slots at +1844 (0x734), stride 48 bytes.
    // +0: m_fFlags, +4: m_fSequenceFinished, +20: m_flWeight
    auto* base = static_cast<unsigned char*>(entity);
    for (int i = 0; i < 4; ++i) {
        auto* layer = base + 1844 + 48 * i;
        *reinterpret_cast<int*>(layer + 0) = 0;
        *reinterpret_cast<int*>(layer + 4) = 1;
        *reinterpret_cast<float*>(layer + 20) = 0.0f;
    }
}

char __fastcall enter_grapple_state_hook(void* self, void*, void* partner, int role, int type,
                                         int pos, const float* origin, float yaw, char holster) {
    const char ok = orig_enter_grapple(self, partner, role, type, pos, origin, yaw, holster);
    if (!live_victim_animation) return ok;
    if (ok && self) {
        __try {
            // Stop any active navigation goal so PerformMovement cannot snap the victim back
            // to walking/idle on the next AI tick.
            void* navigator = *reinterpret_cast<void**>(static_cast<unsigned char*>(self) + 23860);
            if (navigator && nav_clear_goal) {
                nav_clear_goal(navigator);
            }
            // Clear lingering gesture/flinch/posture overlays so they cannot mask feeding.
            clear_server_overlays(self);
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return ok;
}

int __fastcall perform_movement_hook(void* self, void*, float interval, int enable_movement) {
    if (live_victim_animation && self && is_server_grapple_victim(self)) {
        // Victim's position and animation are driven by the grapple; letting CAI_Navigator::Move
        // run overwrites m_nSequence with ACT_WALK / ACT_IDLE.
        return 0;
    }
    return orig_perform_movement(self, interval, enable_movement);
}

int __fastcall set_disposition_hook(void* self, void*, const char* name, int level) {
    if (!live_victim_animation || !self || !is_server_grapple_victim(self)) {
        return orig_set_disposition(self, name, level);
    }
    // Preserve active grapple sequence/activity across mid-feed disposition changes.
    auto* words = static_cast<std::uint32_t*>(self);
    const std::uint32_t saved_seq = words[444];       // +0x6F0 m_nSequence
    const std::uint32_t saved_cyc = words[446];       // +0x6F8 m_flCycle
    const std::uint32_t saved_act = words[1019];      // +0xFEC m_Activity
    const std::uint32_t saved_ideal_act = words[1020];// +0xFF0 m_IdealActivity
    const std::uint32_t saved_ideal_seq = words[5939];// +0x5CCC m_nIdealSequence
    const int res = orig_set_disposition(self, name, level);
    words[444] = saved_seq;
    words[446] = saved_cyc;
    words[1019] = saved_act;
    words[1020] = saved_ideal_act;
    words[5939] = saved_ideal_seq;
    return res;
}

int __fastcall set_grapple_activity_hook(void* self, void*, int activity) {
    if (!live_victim_animation) return orig_set_grapple_activity(self, activity);
    const bool prev_in = in_set_grapple_activity;
    in_set_grapple_activity = true;
    const int res = orig_set_grapple_activity(self, activity);
    in_set_grapple_activity = prev_in;
    if (!self || !feed_server) return res;
    __try {
        auto* words = static_cast<std::uint32_t*>(self);
        void* victim = nullptr;
        if (words[1359] == 0u) victim = resolve_server_ehandle(words[1358]);
        else if (words[1359] == 1u) victim = self;
        if (victim) {
            auto* vwords = static_cast<std::uint32_t*>(victim);
            // Keep NPC animation intent in sync with the assigned grapple sequence and ensure no
            // gesture overlay masks it. CBaseEntity+148 (dword[37]) is the cached CAI_BaseNPC*.
            if (is_server_npc(victim) && vwords[1359] == 1u) {
                vwords[1021] = vwords[1019]; // m_IdealTranslatedActivity = m_Activity
                vwords[5939] = vwords[444];  // m_nIdealSequence = m_nSequence
                clear_server_overlays(victim);
                void* navigator = *reinterpret_cast<void**>(static_cast<unsigned char*>(victim) + 23860);
                if (navigator && nav_clear_goal) nav_clear_goal(navigator);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return res;
}

// Block unauthorized ResetSequence / SetActivity calls on an active grapple victim.
// LeaveGrappleState clears m_GrappleRole/Partner to -1 before restoring normal animation,
// so normal grapple exit is unaffected.
int __fastcall set_activity_hook(void* self, void*, int act, int translated, int seq) {
    if (live_victim_animation && self && !in_set_grapple_activity && is_server_grapple_victim(self)) {
        return 0;
    }
    return orig_set_activity(self, act, translated, seq);
}

int __fastcall reset_sequence_hook(void* self, void*, int seq) {
    if (live_victim_animation && self && !in_set_grapple_activity && is_server_grapple_victim(self)) {
        return 0;
    }
    return orig_reset_sequence(self, seq);
}

void install_world() {
    live_victim_animation = enabled("feeding_victim_animation");
    if (!live_victim_animation || world_installed) return;
    if (!server_profile_supported()) {
        host->log("Feeding victim animation fix (server) disabled: unsupported server profile.");
        return;
    }
    const HMODULE mod = GetModuleHandleW(L"vampire.dll");
    if (!mod) return;
    const auto base = reinterpret_cast<std::uintptr_t>(mod);
    const auto bytes = reinterpret_cast<const unsigned char*>(base);

    // Verify CAI_Navigator::ClearGoal (+0x2EE270) before calling it from EnterGrappleState.
    const unsigned char expected_clear_goal[] = {0x56,0x8b,0xf1,0xe8,0x13,0xb6,0xd1,0xff,0x8b,0x06,0x8b,0xce,0xff,0x50,0x1c};
    if (std::memcmp(bytes + 0x2ee270, expected_clear_goal, sizeof(expected_clear_goal)) == 0) {
        nav_clear_goal = reinterpret_cast<NavigatorClearGoalFn>(base + 0x2ee270);
    } else {
        nav_clear_goal = nullptr;
        host->log("Feeding victim animation fix: ClearGoal bytes differ; skipping navigator reset.");
    }

    feed_server = base;
    unsigned installed = 0;

    // 1. CAI_BaseNPCTroika::EnterGrappleState (+0x2B5C00)
    const unsigned char expected_enter[] = {0x55,0x56,0x57,0x8b,0xf9,0x33,0xed};
    void* tramp = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + 0x2b5c00),
            expected_enter, sizeof(expected_enter), reinterpret_cast<void*>(enter_grapple_state_hook), &tramp) == BLSE_HOOK_OK) {
        orig_enter_grapple = reinterpret_cast<EnterGrappleStateFn>(tramp);
        ++installed;
    }

    // 2. CAI_BaseNPC::PerformMovement (+0x26C120)
    const unsigned char expected_move[] = {0x83,0xec,0x08,0x53,0x55,0x8b,0xe9};
    tramp = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + 0x26c120),
            expected_move, sizeof(expected_move), reinterpret_cast<void*>(perform_movement_hook), &tramp) == BLSE_HOOK_OK) {
        orig_perform_movement = reinterpret_cast<PerformMovementFn>(tramp);
        ++installed;
    }

    // 3. CAI_BaseNPCTroika::SetDisposition (+0x2C0F70)
    const unsigned char expected_disp[] = {0x53,0x8b,0x5c,0x24,0x08,0x55,0x56,0x57};
    tramp = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + 0x2c0f70),
            expected_disp, sizeof(expected_disp), reinterpret_cast<void*>(set_disposition_hook), &tramp) == BLSE_HOOK_OK) {
        orig_set_disposition = reinterpret_cast<SetDispositionFn>(tramp);
        ++installed;
    }

    // 4. CBaseCombatCharacter::SetGrappleActivity (+0x32A100)
    const unsigned char expected_act[] = {0x81,0xec,0x10,0x01,0x00,0x00,0x55};
    tramp = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + 0x32a100),
            expected_act, sizeof(expected_act), reinterpret_cast<void*>(set_grapple_activity_hook), &tramp) == BLSE_HOOK_OK) {
        orig_set_grapple_activity = reinterpret_cast<SetGrappleActivityFn>(tramp);
        ++installed;
    }

    // 5. CBaseAnimating::ResetSequence (+0x260A50)
    const unsigned char expected_reset_seq[] = {0x53,0x55,0x8b,0x5c,0x24,0x0c};
    tramp = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + 0x260a50),
            expected_reset_seq, sizeof(expected_reset_seq), reinterpret_cast<void*>(reset_sequence_hook), &tramp) == BLSE_HOOK_OK) {
        orig_reset_sequence = reinterpret_cast<ResetSequenceFn>(tramp);
        ++installed;
    }

    // 6. CAI_BaseNPC::SetActivity (+0x272400)
    const unsigned char expected_set_act[] = {0x53,0x8b,0x5c,0x24,0x10};
    tramp = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(base + 0x272400),
            expected_set_act, sizeof(expected_set_act), reinterpret_cast<void*>(set_activity_hook), &tramp) == BLSE_HOOK_OK) {
        orig_set_activity = reinterpret_cast<SetActivityFn>(tramp);
        ++installed;
    }

    world_installed = true;
    char msg[160];
    sprintf_s(msg, "Feeding victim animation fix (server): %u/6 hooks installed.", installed);
    host->log(msg);
}

// ============================================================================================
// Screen-process fixes (client.dll + engine.dll)
// ============================================================================================
std::uintptr_t feed_client = 0;
std::uintptr_t feed_engine = 0;

// --- Bug 1a (client): C_BaseCombatCharacter::GetInterpolatedCycle (+0x99E20) ---
using GetInterpCycleFn = float (__thiscall*)(void*, float, int, float*, float, float);
using SeqDurationFn = float (__thiscall*)(void*, int, const float*);
using GetSeqDescFn = const unsigned char* (__thiscall*)(void*, int);
using GetStudioHdrFn = void* (__thiscall*)(void*, int);
using StudioGetPoseParamFn = const void* (__cdecl*)(void*, int);

GetInterpCycleFn orig_bcc_interp_cycle = nullptr;
GetInterpCycleFn base_anim_interp_cycle = nullptr;
SeqDurationFn anim_seq_duration = nullptr;
GetSeqDescFn anim_get_seqdesc = nullptr;
GetStudioHdrFn anim_get_studiohdr = nullptr;
StudioGetPoseParamFn studio_get_pose_param = nullptr;

float __fastcall bcc_get_interpolated_cycle_hook(void* self, void*, float cycle, int seq,
                                                 float* pose_params, float playback_rate, float dt) {
    if (!live_victim_animation || !self || !feed_client || !base_anim_interp_cycle || !anim_seq_duration || !anim_get_seqdesc) {
        return orig_bcc_interp_cycle(self, cycle, seq, pose_params, playback_rate, dt);
    }
    __try {
        const auto words = static_cast<const std::uint32_t*>(self);
        const std::uint32_t handle = words[1063]; // +0x109C m_hGrappleAnimDriver
        if (handle != 0xffffffffu && static_cast<int>(words[399]) == seq) {
            const auto entries = *reinterpret_cast<const std::uint32_t* const*>(feed_client + 0x2b8e98);
            if (entries) {
                const auto slot = entries + 3 * (handle & 0x1fffu);
                if (slot[2] == (handle >> 13) && slot[1] != 0u) {
                    auto* driver_ent = reinterpret_cast<const std::uint32_t*>(slot[1]);
                    void* driver = reinterpret_cast<void*>(driver_ent[252]); // +0x3F0 C_BaseAnimating*
                    if (driver && driver != self) {
                        auto* dwords = static_cast<std::uint32_t*>(driver);
                        auto* dvt = *reinterpret_cast<void***>(driver);
                        using GetInterpFracFn = float (__thiscall*)(void*);
                        using GetPoseParamFn = float (__thiscall*)(void*, int, std::uint32_t, std::uint32_t, float);
                        const float frac = reinterpret_cast<GetInterpFracFn>(dvt[488 / 4])(driver);
                        float driver_pose[24] = {};
                        void* hdr = anim_get_studiohdr(driver, -1);
                        if (hdr) {
                            for (int i = 0; i < 24; ++i) {
                                if (!studio_get_pose_param(hdr, i)) break;
                                driver_pose[i] = reinterpret_cast<GetPoseParamFn>(dvt[516 / 4])(
                                    driver, i, dwords[349 + i], dwords[349 + 24 + i], frac);
                            }
                        }
                        const float driver_cycle = reinterpret_cast<GetInterpCycleFn>(dvt[484 / 4])(
                            driver, *reinterpret_cast<const float*>(dwords + 402), static_cast<int>(dwords[399]),
                            driver_pose, *reinterpret_cast<const float*>(dwords + 400), frac * 0.1f);
                        const float victim_dur = anim_seq_duration(self, seq, pose_params);
                        const float driver_dur = anim_seq_duration(driver, static_cast<int>(dwords[399]), driver_pose);
                        const unsigned char* seqdesc = anim_get_seqdesc(self, seq);
                        const bool looping = seqdesc && (seqdesc[8] & 1) != 0;
                        const float fallback = base_anim_interp_cycle(self, cycle, seq, pose_params, playback_rate, dt);
                        return sync_grapple_cycle(driver_cycle, driver_dur, victim_dur, looping, fallback);
                    }
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return orig_bcc_interp_cycle(self, cycle, seq, pose_params, playback_rate, dt);
}

// --- Bug 1b (engine.dll + client.dll): smart occlusion-only feeding wall/entity culling ---
using RecursiveWorldNodeFn = void (__cdecl*)(void*, unsigned int);
using AddSurfaceFn = int (__cdecl*)(int);
using SetupFeedingModelRenderFn = char (__thiscall*)(void*, void*, unsigned char*);

RecursiveWorldNodeFn orig_recursive_world_node = nullptr;
AddSurfaceFn orig_add_surface = nullptr;
SetupFeedingModelRenderFn orig_setup_feeding_model = nullptr;

bool in_feed_world_walk = false;

void __cdecl recursive_world_node_call_hook(void* root_node, unsigned int clip_flags) {
    if (!feed_engine || !orig_recursive_world_node) return;
    if (!live_wall_culling) {
        orig_recursive_world_node(root_node, clip_flags);
        return;
    }
    auto* feed_active = reinterpret_cast<int*>(feed_engine + 0x1306604);
    const int saved = *feed_active;
    if (saved != 0) {
        // Disable the engine's blunt "any vertex Z > player eye Z" cull inside R_RecursiveWorldNode,
        // and let our R_AddSurface hook cull only surfaces that actually occlude the camera's view.
        *feed_active = 0;
        in_feed_world_walk = true;
    }
    orig_recursive_world_node(root_node, clip_flags);
    if (saved != 0) {
        in_feed_world_walk = false;
        *feed_active = saved;
    }
}

int __cdecl add_surface_call_hook(int surf_idx) {
    if (live_wall_culling && in_feed_world_walk && feed_engine && surf_idx >= 0) {
        __try {
            const auto world = *reinterpret_cast<const unsigned char* const*>(feed_engine + 0xb42aec);
            if (world) {
                const auto surfaces2 = *reinterpret_cast<const unsigned char* const*>(world + 0x120);
                const auto surfaces1 = *reinterpret_cast<const unsigned char* const*>(world + 0x11c);
                const auto surf_edges = *reinterpret_cast<const std::uint16_t* const*>(world + 0x12c);
                const auto vertexes = *reinterpret_cast<const float* const*>(world + 0xe0);
                if (surfaces2 && surfaces1 && surf_edges && vertexes) {
                    const auto* s2 = surfaces2 + 32 * surf_idx;
                    const auto* plane = *reinterpret_cast<const float* const*>(s2 + 8);
                    const int num_verts = *reinterpret_cast<const int*>(s2 + 20);
                    const int first_vert = *reinterpret_cast<const int*>(surfaces1 + 152 * surf_idx + 4);
                    if (plane && num_verts > 0 && num_verts <= 128 && first_vert >= 0) {
                        float mins[3] = {1e30f, 1e30f, 1e30f};
                        float maxs[3] = {-1e30f, -1e30f, -1e30f};
                        for (int i = 0; i < num_verts; ++i) {
                            const unsigned v_idx = surf_edges[first_vert + i];
                            const float* v = vertexes + 3 * v_idx;
                            if (v[0] < mins[0]) mins[0] = v[0];
                            if (v[1] < mins[1]) mins[1] = v[1];
                            if (v[2] < mins[2]) mins[2] = v[2];
                            if (v[0] > maxs[0]) maxs[0] = v[0];
                            if (v[1] > maxs[1]) maxs[1] = v[1];
                            if (v[2] > maxs[2]) maxs[2] = v[2];
                        }
                        const auto* cam = reinterpret_cast<const float*>(feed_engine + 0xa42cd0);
                        const auto* player_eye = reinterpret_cast<const float*>(feed_engine + 0x130659c);
                        if (feed_surface_occludes_view(cam, player_eye, plane, plane[3], mins, maxs)) {
                            return 0;
                        }
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    return orig_add_surface(surf_idx);
}

char __fastcall setup_feeding_model_render_hook(void* view_render, void*, void* entity, unsigned char* skip) {
    if (!live_wall_culling || !view_render || !skip || !feed_client || !feed_engine) {
        return orig_setup_feeding_model(view_render, entity, skip);
    }
    const auto* vr_bytes = static_cast<const unsigned char*>(view_render);
    // Only customize when feeding view is active and entity is non-null.
    if (vr_bytes[1096] == 0 || !entity) {
        return orig_setup_feeding_model(view_render, entity, skip);
    }
    const char result = orig_setup_feeding_model(view_render, entity, skip);
    if (*skip == 0) return result;
    // Original function chose to hide this non-participant entity purely because its maxs.z exceeded
    // player_maxs.z + 10. Keep it visible unless its bounding box actually occludes the camera ray!
    __try {
        const auto* player = *reinterpret_cast<const unsigned char* const*>(feed_client + 0x4a0d50);
        if (!player) return result;
        // Walk move-parent chain to match original entity bounds.
        const auto* root = static_cast<const std::uint32_t*>(entity);
        const auto* entries = *reinterpret_cast<const std::uint32_t* const*>(feed_client + 0x2b8e98);
        if (entries) {
            for (int depth = 0; depth < 16; ++depth) {
                const std::uint32_t h = root[98];
                if (h == 0xffffffffu) break;
                const auto* slot = entries + 3 * (h & 0x1fffu);
                if (slot[2] != (h >> 13) || slot[1] == 0u) break;
                root = reinterpret_cast<const std::uint32_t*>(slot[1]);
            }
        }
        float ent_mins[3] = {}, ent_maxs[3] = {};
        using WorldSpaceBoundsFn = void (__thiscall*)(const void*, float*, float*);
        const auto* collidable = root + 100;
        const auto* col_vt = *reinterpret_cast<void* const* const*>(collidable);
        reinterpret_cast<WorldSpaceBoundsFn>(col_vt[60 / 4])(collidable, ent_mins, ent_maxs);

        const auto* cam = reinterpret_cast<const float*>(feed_engine + 0xa42cd0);
        const auto* player_eye = reinterpret_cast<const float*>(feed_engine + 0x130659c);
        if (!feed_entity_occludes_view(cam, player_eye, ent_mins, ent_maxs)) {
            *skip = 0;
            // Apply the same feeding spotlight material override that original LABEL_17 does.
            if (vr_bytes[1097] != 0) {
                void* studio_render = *reinterpret_cast<void**>(feed_client + 0x4a57d8);
                if (studio_render) {
                    auto* sr_vt = *reinterpret_cast<void***>(studio_render);
                    using SetMatOverrideFn = void (__thiscall*)(void*, void*);
                    reinterpret_cast<SetMatOverrideFn>(sr_vt[16 / 4])(
                        studio_render, reinterpret_cast<void*>(feed_client + 0x192880));
                }
            }
            return 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return result;
}

// --- Bug 1c (engine.dll): CEngineClient::IsBoxVisible_Area (+0x1BA50) ---
using IsBoxVisibleAreaFn = int (__thiscall*)(void*, const float*, const float*, int);
using CullBoxFrustumFn = unsigned char (__cdecl*)(const float*, const float*, const void*);

IsBoxVisibleAreaFn orig_is_box_visible_area = nullptr;
CullBoxFrustumFn engine_cull_box_frustum = nullptr;

int __fastcall is_box_visible_area_hook(void* self, void*, const float* mins, const float* maxs, int area) {
    if (live_visibility_fix && feed_engine && engine_cull_box_frustum && mins && maxs) {
        const int feed_active = *reinterpret_cast<const int*>(feed_engine + 0x1306604);
        const unsigned char viewer_in_solid = *reinterpret_cast<const unsigned char*>(feed_engine + 0x1198874);
        if (feed_active != 0 || viewer_in_solid != 0) {
            // Test against the main view frustum (engine.dll+0xA6CF48) instead of stale or
            // cross-portal g_AreaFrustums[area], matching R_CullNode's own fallback.
            const void* main_frustum = reinterpret_cast<const void*>(feed_engine + 0xa6cf48);
            return engine_cull_box_frustum(mins, maxs, main_frustum) == 0 ? 1 : 0;
        }
    }
    return orig_is_box_visible_area(self, mins, maxs, area);
}

void install_prop_culling() {
    if (orig_setup_feeding_model) return;
    const unsigned char exp_ent_cull[] = {0x83,0xec,0x30,0x53,0x55};
    void* tramp = nullptr;
    if (host->hook_function(host->context, reinterpret_cast<void*>(feed_client + 0x192aa0),
            exp_ent_cull, sizeof(exp_ent_cull), reinterpret_cast<void*>(setup_feeding_model_render_hook), &tramp) == BLSE_HOOK_OK) {
        orig_setup_feeding_model = reinterpret_cast<SetupFeedingModelRenderFn>(tramp);
        host->log("Feeding prop culling fix (client) enabled: sightline occlusion only.");
    }
}

// engine.dll+0x78440 (R_CullBox) is the game's, or its first five bytes jump to a replacement
// (fast_view), which is then called instead.
bool cull_box_known(const unsigned char* code) {
    const unsigned char whole[] = {0x53,0x8b,0x5c,0x24,0x08,0x56,0x8b,0x74,0x24,0x14,0x57};
    return (code[0] == 0xe9 || std::memcmp(code, whole, 5) == 0) && std::memcmp(code + 5, whole + 5, sizeof(whole) - 5) == 0;
}

void install_screen() {
    const HMODULE client_mod = GetModuleHandleW(L"client.dll");
    const HMODULE engine_mod = GetModuleHandleW(L"engine.dll");
    const bool client_ok = client_mod && supported(client_mod);
    const bool engine_ok = engine_mod && build_check::known(engine_mod, build_check::engine_profile, client_log);
    feed_client = client_ok ? reinterpret_cast<std::uintptr_t>(client_mod) : 0;
    feed_engine = engine_ok ? reinterpret_cast<std::uintptr_t>(engine_mod) : 0;

    // 1. Client-side grapple animation cycle sync fix (Bug 1a)
    live_victim_animation = enabled("feeding_victim_animation");
    if (live_victim_animation && !screen_victim_installed && client_ok) {
        const auto cb = reinterpret_cast<const unsigned char*>(feed_client);
        const unsigned char exp_base[] = {0x83,0xec,0x08,0x56,0x8b,0xf1,0x57,0x8b,0x7c,0x24,0x18};
        const unsigned char exp_dur[]  = {0x53,0x55,0x56,0x57,0x8b,0x7c,0x24,0x14,0x8b,0xd9};
        const unsigned char exp_seq[]  = {0x53,0x8b,0x5c,0x24,0x08,0x55,0x56,0x57,0x8b,0xe9};
        const unsigned char exp_hdr[]  = {0x8b,0x44,0x24,0x04,0x56,0x85,0xc0,0x8b,0xf1};
        const unsigned char exp_pose[] = {0x53,0x55,0x56,0x57,0x8b,0x7c,0x24,0x14,0x33,0xdb};
        const unsigned char exp_hook[] = {0x83,0xec,0x70,0x8b,0xd1,0x56};
        if (std::memcmp(cb + 0x8fa70, exp_base, sizeof(exp_base)) == 0 &&
            std::memcmp(cb + 0x95910, exp_dur, sizeof(exp_dur)) == 0 &&
            std::memcmp(cb + 0x96830, exp_seq, sizeof(exp_seq)) == 0 &&
            std::memcmp(cb + 0x8f900, exp_hdr, sizeof(exp_hdr)) == 0 &&
            std::memcmp(cb + 0x8d930, exp_pose, sizeof(exp_pose)) == 0) {
            base_anim_interp_cycle = reinterpret_cast<GetInterpCycleFn>(feed_client + 0x8fa70);
            anim_seq_duration = reinterpret_cast<SeqDurationFn>(feed_client + 0x95910);
            anim_get_seqdesc = reinterpret_cast<GetSeqDescFn>(feed_client + 0x96830);
            anim_get_studiohdr = reinterpret_cast<GetStudioHdrFn>(feed_client + 0x8f900);
            studio_get_pose_param = reinterpret_cast<StudioGetPoseParamFn>(feed_client + 0x8d930);
            void* tramp = nullptr;
            if (host->hook_function(host->context, reinterpret_cast<void*>(feed_client + 0x99e20),
                    exp_hook, sizeof(exp_hook), reinterpret_cast<void*>(bcc_get_interpolated_cycle_hook), &tramp) == BLSE_HOOK_OK) {
                orig_bcc_interp_cycle = reinterpret_cast<GetInterpCycleFn>(tramp);
                screen_victim_installed = true;
                host->log("Feeding victim animation cycle sync fix (client) enabled.");
            } else {
                host->log("Feeding victim animation cycle sync fix (client) disabled: hook refused.");
            }
        } else {
            host->log("Feeding victim animation cycle sync fix (client) disabled: helper bytes differ.");
        }
    }

    // 2. Feeding wall & prop occlusion culling fix (Bug 1b)
    live_wall_culling = enabled("feeding_wall_culling");
    if (!screen_wall_installed && engine_ok && orig_recursive_world_node && orig_add_surface &&
        code_check::goes_to(reinterpret_cast<const void*>(feed_engine + 0x8071c), 0xe8, reinterpret_cast<const void*>(recursive_world_node_call_hook)) &&
        code_check::goes_to(reinterpret_cast<const void*>(feed_engine + 0x812cf), 0xe8, reinterpret_cast<const void*>(add_surface_call_hook))) {
        // engine.dll stayed loaded across an engine restart; client.dll is a new one.
        screen_wall_installed = true;
        if (live_wall_culling && client_ok) install_prop_culling();
    }
    if (live_wall_culling && !screen_wall_installed && engine_ok) {
        const auto eb = reinterpret_cast<const unsigned char*>(feed_engine);
        const unsigned char exp_walk_call[] = {0xe8,0x3f,0x08,0x00,0x00};
        const unsigned char exp_add_call[]  = {0xe8,0x9c,0xe8,0xff,0xff};
        void* walk_target = nullptr;
        void* add_target = nullptr;
        if (std::memcmp(eb + 0x8071c, exp_walk_call, sizeof(exp_walk_call)) == 0 &&
            std::memcmp(eb + 0x812cf, exp_add_call, sizeof(exp_add_call)) == 0 &&
            host->hook_call(host->context, reinterpret_cast<void*>(feed_engine + 0x8071c),
                            reinterpret_cast<void*>(recursive_world_node_call_hook), &walk_target) == BLSE_HOOK_OK) {
            orig_recursive_world_node = reinterpret_cast<RecursiveWorldNodeFn>(walk_target);
            if (host->hook_call(host->context, reinterpret_cast<void*>(feed_engine + 0x812cf),
                                reinterpret_cast<void*>(add_surface_call_hook), &add_target) == BLSE_HOOK_OK) {
                orig_add_surface = reinterpret_cast<AddSurfaceFn>(add_target);
                screen_wall_installed = true;
                host->log("Feeding wall culling fix (engine) enabled: sightline occlusion only.");
            } else {
                host->unhook(host->context, reinterpret_cast<void*>(feed_engine + 0x8071c));
                orig_recursive_world_node = nullptr;
                host->log("Feeding wall culling fix (engine) disabled: surface hook refused.");
            }
        } else {
            host->log("Feeding wall culling fix (engine) disabled: call bytes differ or hook conflict.");
        }

        if (client_ok) install_prop_culling();
    }

    // 3. Feeding player & NPC invisibility fix (Bug 1c)
    live_visibility_fix = enabled("feeding_visibility_fix");
    if (!screen_vis_installed && engine_ok && orig_is_box_visible_area && engine_cull_box_frustum &&
        code_check::goes_to(reinterpret_cast<const void*>(feed_engine + 0x1ba50), 0xe9, reinterpret_cast<const void*>(is_box_visible_area_hook)))
        screen_vis_installed = true; // engine.dll stayed loaded across an engine restart
    if (live_visibility_fix && !screen_vis_installed && engine_ok) {
        const auto eb = reinterpret_cast<const unsigned char*>(feed_engine);
        // Full 10-byte signature check includes `call sub_200D5AB0` at +5; only pass the first
        // 5 bytes (`mov eax, [esp+0Ch]; push eax`) to hook_function so the trampoline never copies
        // the PC-relative E8 call without relocation.
        const unsigned char exp_vis_area_sig[] = {0x8b,0x44,0x24,0x0c,0x50,0xe8,0x56,0xa0,0x0b,0x00};
        const unsigned char exp_vis_area_prologue[] = {0x8b,0x44,0x24,0x0c,0x50};
        if (cull_box_known(eb + 0x78440) &&
            std::memcmp(eb + 0x1ba50, exp_vis_area_sig, sizeof(exp_vis_area_sig)) == 0) {
            engine_cull_box_frustum = reinterpret_cast<CullBoxFrustumFn>(feed_engine + 0x78440);
            void* tramp = nullptr;
            if (host->hook_function(host->context, reinterpret_cast<void*>(feed_engine + 0x1ba50),
                    exp_vis_area_prologue, sizeof(exp_vis_area_prologue),
                    reinterpret_cast<void*>(is_box_visible_area_hook), &tramp) == BLSE_HOOK_OK) {
                orig_is_box_visible_area = reinterpret_cast<IsBoxVisibleAreaFn>(tramp);
                screen_vis_installed = true;
                host->log("Feeding entity visibility fix (engine) enabled: frustum fallback for solid/portal camera.");
            } else {
                host->log("Feeding entity visibility fix (engine) disabled: hook refused.");
            }
        } else {
            host->log("Feeding entity visibility fix (engine) disabled: helper bytes differ.");
        }
    }
}

void reset_on_restart() {
    feed_server = 0;
    feed_client = 0;
    feed_engine = 0;
    world_installed = false;
    screen_victim_installed = false;
    screen_wall_installed = false;
    screen_vis_installed = false;
    orig_enter_grapple = nullptr;
    orig_perform_movement = nullptr;
    orig_set_disposition = nullptr;
    orig_set_grapple_activity = nullptr;
    orig_reset_sequence = nullptr;
    orig_set_activity = nullptr;
    in_set_grapple_activity = false;
    nav_clear_goal = nullptr;
    orig_bcc_interp_cycle = nullptr;
    base_anim_interp_cycle = nullptr;
    anim_seq_duration = nullptr;
    anim_get_seqdesc = nullptr;
    anim_get_studiohdr = nullptr;
    studio_get_pose_param = nullptr;
    orig_setup_feeding_model = nullptr;
    // The originals of the engine.dll hooks stay: with some builds of Vampire.exe engine.dll stays
    // loaded across an engine restart, and the hooks in it keep calling them.
    in_feed_world_walk = false;
}

} // namespace feeding_fixes
