#include "game/mission.hpp"
#include "audio/music_director.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "assets/game_files.hpp"
#include "assets/character.hpp"
#include "game/drone.hpp"
#include "game/drone_system.hpp"
#include "game/drone_weap.hpp"
#include "game/player.hpp"
#include "game/ronin_visuals.hpp"
#include "game/sp_common.hpp"
#include "game/weapons.hpp"

namespace nf {

namespace {
constexpr std::uint32_t kShuttleBayLift = 0x060009e9;
constexpr std::uint16_t kPlayerDeadChannel = 98;  // `switch_channels[98]` (0x26fcf2)
constexpr std::size_t kShuttleBayLiftReplacementStream = 8;
constexpr std::uint32_t kSpaceStation = 0x0700001b;
constexpr std::uint32_t kSpaceCouplingCollider = 0x02000a41;
constexpr float kSpaceCouplingOpen = 641;
constexpr std::size_t kSpaceCouplingHits = 3;   // each coupling script holds three times (event 3)
}  // namespace

MissionSystem::MissionSystem(Level& level, std::uint32_t level_id, const MissionEntry& entry, WeaponSystem& weapons,
                             sp::SpSystem* sp, const ChannelTable* carried)
    : level_(level), level_id_(level_id), entry_(entry), weapons_(weapons), sp_(sp),
      objects_(std::make_unique<SpObjects>(level, level_id, channels_, sp ? sp->config().difficulty : 2)) {
    // Channels of the earlier sections come first: Mission_Init leaves them alone and only presets
    // this section's objectives over them.
    if (carried)
        for (int ch = 1; ch < 256; ++ch) channels_.set(ch, (*carried)[std::size_t(ch)] != 0);
    // `Mission_Init`: objectives start announced or waiting; channels preset from +13.
    for (const MissionObjective& o : entry_.objectives) {
        Objective obj;
        obj.def = o;
        // `Mission_MonitorObjectives` treats both 0 and 255 as "no second channel".
        obj.state = (o.channel2 != 0 && o.channel2 != 255) ? ObjectiveState::WaitSecond : ObjectiveState::Announce;
        objectives_.push_back(obj);
        if (o.channel != 0) channels_.set(int(o.channel), o.init != 0);
    }
    objects_->build();
    weapons_.set_mission_targets(objects_->mission_targets());
    if (level_id_ == kSpaceStation && level_.map()) {
        const auto& placements = level_.placements();
        const auto& statics = level_.map()->chunk.statics;
        for (std::size_t i = 0; i < placements.size(); ++i) {
            const auto& entry = statics[placements[i].instance];
            if (entry.object_class() == 0x38) {
                space_laser_overload_ = SpaceLaserOverload{float(entry.param(3)),
                    std::uint16_t(entry.param(7)), entry.param(2)};
            }
            if (entry.object_class() != 0x39 || entry.param(4) < 1 || entry.param(4) > space_missiles_.size())
                continue;
            auto& missile = space_missiles_[entry.param(4) - 1];
            missile.placement = i;
            missile.deploy = entry.param(0);
            missile.launch = entry.param(1);
            missile.divert = entry.param(2);
            missile.delay = float(entry.param(3));
            missile.launch_result = std::uint16_t(entry.param(5));
            missile.disabled_result = std::uint16_t(entry.param(6));
            missile.start = std::uint16_t(entry.param(7));
        }
        for (const auto& placed : placements) {
            const auto& entry = statics[placed.instance];
            // Reusable ScriptPlayers park their disarm tracks on the missile's exposure channel.
            if (entry.object_class() != 0xd9 || entry.param(7) != 20 ||
                entry.param(9) < 31 || entry.param(9) > 38) continue;
            space_missiles_[entry.param(9) - 31].coupling = entry.param(0);
        }
    }
    if ((level_id_ == 0x07000008 || level_id_ == 0x0700000b) && level_.map()) {
        const auto& map = level_.map()->chunk;
        auto tracks = parse_path_data(map);
        for (const auto& ref : static_path_refs(map)) {
            const auto& obj = map.statics[ref.static_index];
            if (obj.object_class() != 0x2f || obj.param(0) != 0 || ref.aux == 0) continue;
            const auto& placements = level_.placements();
            const auto placed = std::find_if(placements.begin(), placements.end(), [&](const Placement& p) {
                return p.instance == ref.static_index;
            });
            if (placed == placements.end() || ref.path_index >= tracks.size() ||
                tracks[ref.path_index].keys.size() < 2) continue;
            EscapeCopter copter{std::size_t(placed - placements.begin()), std::uint16_t(obj.param(6)),
                std::uint16_t(obj.param(7)), std::uint16_t(obj.param(3)), ref.aux,
                obj.param(4), obj.param(5), std::move(tracks[ref.path_index])};
            const int difficulty = sp_ ? sp_->config().difficulty : 2;
            copter.health = copter.max_health = 299.0f * (difficulty == 2 ? 1.5f : difficulty == 3 ? 2.0f : 1.0f);
            copter.pose = placed->transform;
            const auto& hull = level_.chunks()[placed->chunk].chunk.models[placed->model];
            copter.hull_model = std::uint32_t(hull.hash);
            escape_copter_ = std::move(copter);
            break;
        }
    }
    if (sp_) {
        sp_->drones().callbacks().on_drop_weapon = [this](drone::Drone& d) { drop_drone_weapon(d); };
        sp_->on_alarm_pressed = [this](const Vec3& point) {
            const auto channel = objects_->alarm_switch_near(point);
            if (channel == 0) return false;
            set_channel(channel, 1);
            return true;
        };
        sp_->on_mission_fail = [this](drone::Drone&, int reason, std::uint32_t label) {
            if (state_ != State::Playing) return;
            // DoorGuardHandler reports a blown cover failure through switch 99.
            if (reason == 0xc) {
                set_channel(99, 1);
                label = 0x04000033;
            }
            fail_mission(label);
        };
    }
}

MissionSystem::~MissionSystem() = default;

MissionSystem::ChannelTable MissionSystem::channel_table() const {
    ChannelTable table{};
    for (int ch = 1; ch < 256; ++ch) table[std::size_t(ch)] = channels_.on(ch);
    // Trigger_Update consumes the channel that fired the load, so it does not arrive set. Clearing it
    // in the live table does not hold, because the drone layer's copy writes it back each tick.
    table[objects_->consumed_exit_channel()] = 0;
    return table;
}

void MissionSystem::set_section_handoffs(std::map<std::uint32_t, std::uint16_t> handoffs) {
    section_handoffs_ = handoffs;
    objects_->set_section_handoffs(std::move(handoffs));
}

void MissionSystem::drop_drone_weapon(drone::Drone& d) {
    const int id = std::exchange(d.weapon, 0);
    if (id <= 0 || id >= WeaponTable::kWeaponCount) return;
    const WeaponTable& table = weapons_.table();
    const WeaponDef& weapon = table.weapon(id);
    if (weapon.pickup_celglist == 0) return;

    // The pickup starts at the gun's pose in the hand and falls from there (SpObjects::fall_weapon_drop).
    const Mat4 transform = drone::weap::drop_transform(d, weapon);
    const auto add = [&](int item, int rounds) {
        const auto hash = table.weapon(item).pickup_celglist;
        const auto ref = d.sys->bank().find_model(hash);
        if (!ref || ref->chunk >= level_.chunks().size()) return;
        const auto& models = level_.chunks()[ref->chunk].chunk.models;
        if (ref->model >= models.size() || std::uint32_t(models[ref->model].hash) != hash) return;
        objects_->add_weapon_drop({ref->chunk, ref->model, SIZE_MAX, transform}, item, rounds);
    };
    // Pickup_CreateSimple (0x18f348): the NPC-only variants 106 and 110 drop as the campaign weapon 51,
    // and these ids never leave a pickup.
    int item = weapon.base;
    if (item == 106 || item == 110) item = 51;
    const bool no_pickup = item == 1 || item == 69 || item == 71 || item == 80 || item == 81 || item == 83;
    const int rounds = drone::weap::drop_rounds(weapon);   // the draw happens before the pickup is refused
    if (!no_pickup) add(item, rounds);
    // AIMS-20 also drops its grenade ammunition as a separate item.
    if (weapon.base == 26) {
        const auto& ammo = table.weapon(27);
        const float scale = game_rng().frand(0.5f) + 0.25f;
        add(27, int(std::lrintf(float(ammo.clip_size) * scale)));
    }
}

void MissionSystem::add_scripts(std::vector<std::pair<std::uint32_t, CutsceneBin>> scripts) {
    // Append: frontends add entries one at a time (`session_sp`) or all at once (`nfgame`).
    scripts_.insert(scripts_.end(), std::make_move_iterator(scripts.begin()), std::make_move_iterator(scripts.end()));
}

void MissionSystem::apply_loadout(int slot) {
    // `Player_InitWeapon` fresh-start grants (docs/spec-weapons.md §10), by level low byte.
    const std::uint32_t lv = level_id_ & 0xFF;
    auto give = [&](int id, int rounds) { weapons_.give_weapon(slot, id, rounds); };
    auto upgrade = [&](int base, int rounds) { give(weapons_.table().upgrade(base), rounds); };
    const bool ram = false;  // RamLoad continuations restore on transitions (ram_load)
    (void)ram;
    if (lv == 0x01) {
        upgrade(6, 48);
        upgrade(74, 999);
        give(91, 999);  // v38 "Shaver" gadget [INFERENCE width: id 91]
        weapons_.select_weapon(slot, weapons_.table().upgrade(6));
    } else if (lv == 0x05 || lv == 0x06) {
        upgrade(6, 48);
        upgrade(74, 999);
        give(80, 0);
        give(84, 0);
        weapons_.select_weapon(slot, weapons_.table().upgrade(6));
    } else if (lv == 0x07 || lv == 0x08) {
        upgrade(6, 48);
        upgrade(74, 999);
        give(80, 0);
        give(84, 0);
        weapons_.select_weapon(slot, 1);  // fists
    } else if (lv == 0x09 || lv == 0x0A || lv == 0x0B) {
        upgrade(6, 48);
        upgrade(74, 999);
        upgrade(86, 0);
        give(88, 0);
        give(80, 0);
        upgrade(67, 999);
        give(91, 999);
        weapons_.select_weapon(slot, weapons_.table().upgrade(67));
    } else if (lv == 0x0C || lv == 0x0D) {
        upgrade(6, 48);
        upgrade(30, 999);
        upgrade(74, 999);
        give(80, 0);
        give(84, 0);
        give(88, 0);
        weapons_.select_weapon(slot, weapons_.table().upgrade(30));
    } else if (lv == 0x11 || lv == 0x12 || lv == 0x13 || lv == 0x4A) {
        give(16, 7);
        give(80, 0);
        weapons_.select_weapon(slot, 16);
    } else if (lv >= 0x14 && lv <= 0x17) {
        upgrade(6, 48);
        give(17, 12);
        give(52, 5);
        give(55, 5);
        upgrade(74, 999);
        give(80, 0);
        give(84, 0);
        upgrade(86, 0);
        weapons_.select_weapon(slot, 17);
    } else if (lv >= 0x18 && lv <= 0x1B) {
        give(51, 999);
        weapons_.give_armour(slot, 50.0f);
        weapons_.select_weapon(slot, 51);
    } else {
        upgrade(6, 48);  // debug/unknown levels: pistol + taser like 01
        upgrade(74, 999);
        weapons_.select_weapon(slot, weapons_.table().upgrade(6));
    }
    upgrade(0x4e, 999);  // Player_InitWeapon equips the watch laser after the level-specific loadout
}

MissionSystem::Inventory MissionSystem::ram_save(int slot) const {
    Inventory inv;
    for (int id = 1; id < WeaponTable::kWeaponCount; ++id) {
        if (!weapons_.owns(slot, id)) continue;
        inv.weapons.emplace_back(id, weapons_.clip(slot, id));
    }
    for (int a = 1; a < WeaponTable::kAmmoCount; ++a) {
        const int pool = weapons_.ammo_pool(slot, a);
        if (pool > 0) inv.ammo.emplace_back(a, pool);
    }
    inv.armour = weapons_.armour(slot);
    inv.selected = weapons_.selected_weapon(slot);
    inv.valid = true;
    inv.laser_tests = objects_->laser_tests();
    return inv;
}

void MissionSystem::ram_load(World& world, int slot, const Inventory& inv) {
    if (!inv.valid) return;
    objects_->restore_laser_tests(inv.laser_tests);
    for (const auto& [id, rounds] : inv.weapons) weapons_.give_weapon(slot, id, rounds);
    if (auto* state = weapons_.state(slot)) {
        state->pool.fill(0);
        for (const auto& [type, rounds] : inv.ammo)
            state->pool.at(std::size_t(type)) = std::uint16_t(rounds);
        for (const auto& [id, rounds] : inv.weapons)
            weapons_.restore_clip(slot, id, rounds);
    }
    if (auto* player = world.player(slot)) player->set_armor(inv.armour);
    weapons_.select_weapon(slot, inv.selected);
}

void MissionSystem::pre_tick(World& world, const std::vector<bool>& use, FrameTiming timing,
                             const WeaponEvents* previous_weapon_events) {
    if (!moving_geometry_) {
        if (level_id_ == 0x07000008) {
            for (const auto* room : {"Room_Stairwell_T_1", "Room_Stairwell_T_2", "Room_Stairwell_T_3", "Room_Guardhouse_F2"})
                world.enable_portal_geometry(room);
            world.hide_room_overlap("Room_Guardhouse_F2", "Room_Outside_3");
        } else if (level_id_ == 0x07000002) {
            // The bathhouse interior shell overlaps the south garden behind the exterior facade.
            world.hide_room_overlap("southgarden0", "MergedEntity", true);
        } else if (level_id_ == 0x07000011) {
            // The tower facade cuts across the interior stairs when both rooms are drawn or collide together.
            world.hide_room_overlap("ROOM_StairWell_2", "exterior_cell5_back_right", true);
        }
    }
     // Mines detonate through `WeaponSystem::explode_at` below, which needs the world for its
     // victim gather and shake; the weapon tick (which binds it) runs after this.
     weapons_.attach(world);
     // NOTE: the drone-channel import lives after `objects_->tick` below: the multiplex
     // re-eval unconditionally stores its outputs (e.g. OR-34/164), so importing before the
     // tick would let it stomp drone one-shot writes (deaths, spawner completion) on shared
     // numbers. Import-after + export-merged keeps drone 1-bits sticky in both stores.
    std::vector<SpObjects::Toucher> touchers;
    for (int i = 0; i < World::kMaxPlayers; ++i) {
        Player* p = world.player(i);
        if (!p || !p->alive() || !p->enabled()) continue;
        SpObjects::Toucher t;
        t.pos = p->pos;
        t.radius = 0.55f;
        t.height = 1.0f;
        t.is_player = true;
        t.slot = i;
        const Vec3 base = p->pos - Vec3{0, p->stand_height - p->capsule_radius, 0};
        t.capsule = CylinderQuery{base, p->pos + Vec3{0, 0.5f, 0}, p->capsule_radius};
        if ((level_id_ == 0x0700000a || level_id_ == 0x0700000b) && p->substate == SubState::Crouch)
            t.capsule = CylinderQuery{base, base, p->capsule_radius};
        touchers.push_back(t);
    }
    if (sp_) {
        for (drone::Drone* d : sp_->sp_drones()) {
            if (!d || !d->alive() || d->hidden || d->ghost) continue;
            SpObjects::Toucher t;
            t.pos = d->pos;
            t.radius = 0.5f;
            t.height = 1.0f;
            t.is_player = false;
            t.slot = -1;
            t.capsule = CylinderQuery{d->feet() + Vec3{0, t.radius, 0}, d->pos, t.radius};
            t.skin_hash = d->skin_hash;
            if (d->mv.have_dest && !d->mv.disabled) t.move_target = d->mv.dest;
            touchers.push_back(t);
        }
    }
    const float dt = timing.mul();
    objects_->tick(touchers, use, previous_weapon_events ? *previous_weapon_events : weapons_.events(), dt, &weapons_,
                   [&](int slot, float dmg, DamageType type, const std::array<float, 3>&) {
                       weapons_.hurt_player(slot, dmg, type, -1);
                   }, &world.collision(), moving_geometry_);
    objects_->update_weapon_drops(touchers, dt, weapons_, world.collision(), moving_geometry_);
    const auto& weapon_events = previous_weapon_events ? *previous_weapon_events : weapons_.events();
    if (level_id_ == kSpaceStation) update_space_station(weapon_events, timing);
    // Touch and switch triggers can start a cutscene before the same frame's AI update.
    // Apply its time-zero locks before guards react to Bond entering the trigger.
    start_ready_scripts(world);
    apply_script_locks(world);
    // Script-driven solids (`SP_SetPosRot`): entity poses from the playing scripts become
    // movers before the players collide (one tick behind the script clock: scripts advance
    // in System::tick, after collision).
    std::vector<SpObjects::ScriptEntity> script_ents;
    for (const auto& p : players_) {
        // The two garage lifts publish per-instance meshes in update_script_models.
        // The legacy path makes a solid bounding box of the whole cabin and
        // deduplicates both lifts by model hash, which pushes riders out.
        if (level_id_ == 0x07000009 && (p->id() == 0x0600007d || p->id() == 0x0600007e)) continue;
        // The hatch indicator uses its script anchor; its map models are templates
        // parked at different positions. Drawing those too puts a duplicate in the hall.
        if (level_id_ == 0x0700000a && p->id() == 0x06000708) continue;
        // The bridge and terminal also use their actual mesh collision.
        if (level_id_ == 0x0700000b && (p->id() == 0x06000037 || p->id() == 0x06000035)) continue;
        if (level_id_ == 0x0700004a) continue;  // the lift has a rideable collision mesh
        if (level_id_ == 0x07000016 && p->id() == kShuttleBayLift) continue;  // parented meshes below
        const auto entities = p->entities();
        for (const auto& e : entities) {
            SpObjects::ScriptEntity se;
            se.hash = e.hash;
            se.pos = e.pos;
            se.quat = e.quat;
            // An attached object takes its parent's pose first (`Script_Interp` multiplies by the
            // matrix of the stream at +37), so the second part of a lift rides with the first.
            int parent = e.parent;
            for (std::size_t depth = 0; parent >= 0 && depth < entities.size(); ++depth) {
                const auto up = std::ranges::find_if(entities, [&](const auto& other) {
                    return other.stream == std::size_t(parent);
                });
                if (up == entities.end()) break;
                const auto& a = up->quat;
                const auto b = se.quat;
                const Vec3 v{se.pos[0], se.pos[1], se.pos[2]};
                const Vec3 u{a[0], a[1], a[2]};
                const Vec3 t = cross(u, v) * 2.0f;
                const Vec3 turned = v + t * a[3] + cross(u, t);
                se.pos = {up->pos[0] + turned[0], up->pos[1] + turned[1], up->pos[2] + turned[2]};
                se.quat = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
                           a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                           a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
                           a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
                parent = up->parent;
            }
            script_ents.push_back(se);
        }
    }
    // A script object is a new copy of its model, posed from the script player alone. Posing the
    // template placement instead put a second drawn copy and its boxes wherever the template is
    // parked: in the middle of the rig on 0700001b (which knocked Bond about), and 20 away from the
    // real outside lift and beside the vent grate on 0700000b, and a few metres from the start
    // lift's doors and a hatch on 0700000a and from two objects on 07000009.
    const bool hide_templates = (level_id_ == kSpaceStation || level_id_ == 0x07000009 ||
                                 level_id_ == 0x0700000a || level_id_ == 0x0700000b) &&
                                SpObjects::sp_generic_script_players(level_id_);
    objects_->update_script_entities(script_ents, hide_templates);
    update_escape_copter(world, weapon_events, timing);
    update_moving_geometry(world);
    update_script_models(world, weapon_events);
    if (level_id_ == 0x0700004a) update_shaft_charge(weapon_events, dt);
    update_ceiling_guns(world, dt);
    update_ronins(world, weapon_events, dt);
    const auto illuminated = objects_->update_searchlights(touchers, world.collision(), timing.mul(), moving_geometry_);
    if (level_id_ == 0x07000005 && illuminated) {
        if (sp_ && !spotlight_contact_) sp_->alert_near_spotlight(*illuminated);
        music(2, spotlight_contact_ ? 5 : 3);
    }
    spotlight_contact_ = illuminated.has_value();
    auto boxes = objects_->movers();
    std::erase_if(boxes, [&](const Mover& m) {
        return std::find(door_handles_.begin(), door_handles_.end(), m.id) != door_handles_.end();
    });
    world.objects().set_movers(std::move(boxes));
    // Import drone one-shot writes AFTER the object tick (multiplex re-eval above stores its
    // outputs unconditionally), then export the merged state so drone 1-bits stay sticky.
    if (sp_) {
        for (int i = 0; i < 256; ++i)
            if (!objects_->transient_channel(i) && sp_->channels.on(i)) channels_.set(i, true);
    }
    for (int i = 0; i < 256; ++i) {
        const bool on = channels_.on(i);
        world.objects().set_channel(unsigned(i), on);  // ladders/icons read these
        if (sp_) sp_->channels.set(i, on);
    }
}
void MissionSystem::update_moving_geometry(World& world) {
    if (!moving_geometry_) {
        moving_geometry_ = &world.objects().enable_moving_meshes();
        objects_->add_fuse_colliders(*moving_geometry_);
        for (const auto& door : objects_->doors()) {
            const auto& p = level_.placements()[door.placement];
            if (level_.chunks()[p.chunk].chunk.models[p.model].collision.empty()) continue;
            moving_geometry_->add_model(level_, door.placement, p.chunk, p.model, p.transform);
            door_handles_.push_back(door.placement);
        }
        for (const auto& blocker : objects_->dynamic_blockers()) {
            const auto& p = level_.placements()[blocker.placement];
            moving_geometry_->add_model(level_, blocker.placement, p.chunk, p.model, blocker.pose.value_or(p.transform));
        }
    }
    for (const auto& blocker : objects_->dynamic_blockers())
        moving_geometry_->set_model_enabled(blocker.placement, blocker.visible);
    for (const auto& prop : objects_->breakables()) {
        if (!prop.precise_hits && prop.damaged_model == SIZE_MAX) continue;
        const auto& p = level_.placements()[prop.placement];
        const auto model = prop.broken ? prop.damaged_model : p.model;
        auto [where, added] = breakable_models_.try_emplace(prop.placement, model);
        if (added || where->second != model) {
            if (model == SIZE_MAX) moving_geometry_->set_model_enabled(prop.placement, false);
            else if (prop.is_break && prop.break_type == 2)
                moving_geometry_->add_two_sided_model(level_, prop.placement, p.chunk, model, p.transform);
            else moving_geometry_->set_object_model(level_, prop.placement, model);
            where->second = model;
        }
    }
    for (const auto& draw : objects_->draws()) {
        if (std::find(door_handles_.begin(), door_handles_.end(), draw.placement) != door_handles_.end())
            moving_geometry_->move_model(draw.placement, draw.transform);
    }
    if (level_id_ != 0x07000005 || !character_bank_) return;
    // The truck's rigid chassis is driven by bone 4 in its authored cutscene skin.
    constexpr std::uint32_t truck_skin = 0x05000005, chassis_hash = 0x020003BE;
    const auto actors = script_actors();
    const auto pose = std::find_if(actors.begin(), actors.end(),
                                   [](const auto& actor) { return actor.skin == truck_skin; });
    if (pose == actors.end()) return;
    parked_truck_pose_ = *pose;
    if (!truck_) {
        const auto* skin = character_bank_->skin(truck_skin);
        if (!skin) return;
        auto actor = std::make_unique<CharacterInstance>(*character_bank_, *skin);
        actor->extract_root_motion(false);
        if (!actor->play(pose->script, false)) return;
        truck_ = std::move(actor);
    }
    truck_->set_frame(pose->frame);
    const Mat4 next = truck_->bone_world(4);
    if (!truck_handle_) {
        for (std::size_t c = 0; c < level_.chunks().size(); ++c) {
            const auto& models = level_.chunks()[c].chunk.models;
            for (std::size_t m = 0; m < models.size(); ++m) {
                if (std::uint32_t(models[m].hash) != chassis_hash || models[m].collision.empty()) continue;
                truck_handle_ = level_.placements().size();
                moving_geometry_->add_model(level_, *truck_handle_, c, m, next);
                return;
            }
        }
        return;
    }
    if (Player* player = world.player(0); player && player->enabled() && player->jump_state == 0 &&
        (player->substate == SubState::Walk || player->substate == SubState::Crouch)) {
        const Vec3 sole = player->pos - Vec3{0, player->stand_height, 0};
        const Vec3 from = sole + Vec3{0, 0.2f, 0}, to = sole - Vec3{0, 0.3f, 0};
        const auto support = moving_geometry_->ray(from, to, pick::kIgnoreGhost);
        if (support && support->placement == *truck_handle_ && support->normal[1] > 0.5f) {
            const auto ground = world.collision().ray(from, to, pick::kIgnoreGhost);
            if (!ground || ground->dist >= support->dist - 0.02f) {
                const Vec3 carried = moving_geometry_->carry_point(*truck_handle_, next, player->pos);
                player->settled_pos += carried - player->pos;
                player->pos = carried;
            }
        }
    }
    moving_geometry_->move_model(*truck_handle_, next);
}

void MissionSystem::update_escape_copter(World& world, const WeaponEvents& events, FrameTiming timing) {
    if (!escape_copter_ || !character_bank_) return;
    auto& copter = *escape_copter_;
    objects_->hide_placement(copter.placement);
    const bool rooftop = level_id_ == 0x0700000b;
    constexpr std::uint32_t rotor_sound = 0x10b;
    using SoundAction = CutscenePlayer::SoundAction;
    const auto rotor = [&](SoundAction action) {
        const Vec3 position{copter.pose[12], copter.pose[13], copter.pose[14]};
        sounds_.push_back({{rotor_sound, position, true, action}, SIZE_MAX});
        copter.rotor_playing = action != SoundAction::End;
    };
    if (copter.destroyed || copter.departed || state_ != State::Playing || !channels_.on(copter.start)) {
        if (copter.rotor_playing) rotor(SoundAction::End);
        return;
    }
    if (!copter.flight) copter.flight = play_script(copter.flight_script, true);
    if (!copter.flight) return;

    // These events were traced against the previous tick's aircraft. Use that same
    // hull collider and transform before moving the flight script to its next pose.
    if (copter.hull) {
        const auto& hull = *copter.hull;
        const auto& mesh = level_.mesh(hull.model.chunk, hull.model.model);
        const auto& transform = hull.model.transform;
        const Vec3 origin{transform[12], transform[13], transform[14]};
        const auto hull_impact = [&](const ImpactEvent& impact) {
            return !impact.on_body && impact.placement == hull.handle && impact.weapon >= 0 &&
                   impact.weapon < WeaponTable::kWeaponCount && !(rooftop && impact.weapon == 0x71);
        };
        for (const auto& impact : events.impacts) {
            if (hull_impact(impact))
                copter.health -= weapons_.table().weapon(impact.weapon).damage;
        }
        for (const auto& explosion : events.explosions) {
            if (explosion.weapon < 0 || explosion.weapon >= WeaponTable::kWeaponCount || explosion.radius <= 0)
                continue;
            // Projectile impacts and the explosions they create share the contact point.
            if (std::any_of(events.impacts.begin(), events.impacts.end(), [&](const auto& impact) {
                    return hull_impact(impact) && impact.weapon == explosion.weapon && impact.point == explosion.position;
                })) continue;
            const Vec3 delta = explosion.position - origin;
            const Vec3 local{dot(delta, Vec3{transform[0], transform[1], transform[2]}),
                             dot(delta, Vec3{transform[4], transform[5], transform[6]}),
                             dot(delta, Vec3{transform[8], transform[9], transform[10]})};
            Vec3 nearest{};
            for (int axis = 0; axis < 3; ++axis)
                nearest[axis] = std::clamp(local[axis], mesh.bbox_min[axis], mesh.bbox_max[axis]);
            const float distance = length(local - nearest);
            if (distance < explosion.radius)
                copter.health -= weapons_.table().weapon(explosion.weapon).damage * (1 - distance / explosion.radius);
        }
    }
    if (copter.health <= 0) {
        copter.destroyed = true;
        copter.flight->stop();
        if (copter.rotor_playing) rotor(SoundAction::End);
        if (auto* crash = play_script(copter.crash_script)) crash->set_origin(copter.pose);
        if (rooftop) {
            WeaponDef crash = weapons_.table().weapon(0x62);
            crash.damage = 67.2f;
            crash.blast_radius = 10.0f;
            weapons_.explode_at({copter.pose[12], copter.pose[13], copter.pose[14]}, crash, -1, 1.0f, 0x06000052);
        }
        set_channel(copter.done, 1);
        return;
    }

    // Copter_Create loads the authored framelist and a separate script for the airframe and rotors.
    const auto& keys = copter.path.keys;
    const auto last = keys.size() - 1;
    const auto a = std::min(std::size_t(copter.clock), last - 1);
    const float fraction = copter.clock - float(a);
    const auto q = slerp_acc(keys[a].quat, keys[a + 1].quat, fraction);
    const Vec3 pos = keys[a].pos * (1 - fraction) + keys[a + 1].pos * fraction;
    copter.pose = quat_trans_to_mat({q[0], q[1], q[2], q[3]}, pos);
    copter.flight->set_origin(copter.pose);
    if (rooftop) {
        // Keep the helicopter script staged in the mission scheduler and play only
        // its authored pose cycle here so the articulated rotors follow the hull.
        if (copter.flight->time() + timing.mul() >= 239.0f) copter.flight->stage();
        copter.flight->resume();
        copter.flight->tick(timing.mul());
        copter.flight->pause();
        rotor(copter.rotor_playing ? SoundAction::Move : SoundAction::Start);
    }
    copter.clock += timing.mul() * float(last) / float(copter.path_duration);
    if (copter.clock > float(last)) {
        if (rooftop) {
            // This track takes the aircraft away below roof height and ends offscreen.
            copter.flight->stop();
            rotor(SoundAction::End);
            copter.departed = true;
            return;
        }
        copter.clock = float(std::min(std::size_t(copter.restart_key), last));
    }

    // Copter_Update starts trailing smoke once the aircraft has lost half its health.
    if (copter.health < copter.max_health * .5f) {
        copter.smoke_wait -= timing.mul();
        if (copter.smoke_wait <= 0) {
            copter_smoke_ = transform_point(copter.pose, {0, 2.0f, -3.3f});
            copter.smoke_wait += 6;
        }
    }

    const auto* bond = world.player(0);
    if (!bond || !bond->alive() || !bond->enabled()) return;
    const auto& b = copter.pose;
    const Vec3 aim = bond->eye() - Vec3{0, rooftop ? .4f : 0.f, 0};
    const Vec3 forward{b[8], b[9], b[10]};
    const Vec3 muzzle = transform_point(b, rooftop ? Vec3{0, -2.1f, .4f} : Vec3{.044f, -2.194f, 9});
    const Vec3 direction = normalised(aim - muzzle);
    const bool in_sight = dot(direction, forward) > 0.5f &&
                          world.collision().line_of_sight(muzzle, aim);
    copter.attack_wait -= timing.mul();
    if (!in_sight) copter.burst_remaining = 0;
    if (in_sight && copter.attack_wait <= 0 && copter.burst_remaining <= 0) {
        copter.attack_wait = rooftop ? 300 : 540;
        copter.burst_remaining = rooftop ? 66 : 300;
        copter.shot_wait = 0;
        music(2, 1);
    }
    if (copter.burst_remaining > 0) {
        copter.burst_remaining -= timing.mul();
        copter.shot_wait -= timing.mul();
        if (copter.shot_wait <= 0) {
            weapons_.fire({-1, muzzle, direction}, rooftop ? 0x71 : 0x61, 0x5df);
            copter.shot_wait += 6;
        }
    }
}

std::optional<Vec3> MissionSystem::take_copter_smoke() { return std::exchange(copter_smoke_, std::nullopt); }

bool MissionSystem::hit_copter_hull(const ImpactEvent& impact) const {
    return escape_copter_ && escape_copter_->hull && !impact.on_body &&
           impact.placement == escape_copter_->hull->handle;
}

void MissionSystem::update_shaft_charge(const WeaponEvents& events, float frames) {
    if (!channel(34) || channel(132) || !character_bank_ || state_ != State::Playing) return;
    const auto ref = character_bank_->find_model(0x02000758);  // OBJECT_DemoCharge
    if (!ref || ref->chunk >= level_.chunks().size() ||
        level_.chunks()[ref->chunk].entry.hash != character_bank_->chunks()[ref->chunk].entry.hash) return;
    // Last charge key of 060006cf, in world space at its channel-64 anchor.
    Vec3 position{3.226f, -54.310f, -5.379f};
    Mat4 pose = quat_trans_to_mat({-.3436f, -.159129f, -.119143f, -.917835f}, position);
    float lift_height = shaft_charge_lift_height_;
    for (const auto& script : players_) {
        if (script->id() != 0x06000571) continue;
        for (const auto& lift : script->entities()) {
            if (lift.hash == 0x020005b4) lift_height = lift.transform[13];
        }
    }
    const auto handle = level_.placements().size() + 1;
    if (!shaft_charge_collision_) {
        moving_geometry_->add_model(level_, handle, ref->chunk, ref->model, pose);
        shaft_charge_collision_ = true;
        shaft_charge_lift_height_ = lift_height;
    }
    // On the generic path channel 34 releases the lift as the charge appears, so the charge rides
    // the deck from the start. [INFERENCE: a stuck satchel follows the object it is stuck to
    // (docs/spec-weapons.md); how the original puts this one on the deck was not read.]
    const bool rides = shaft_charge_disarmed_ || SpObjects::sp_generic_script_players(level_id_);
    if (rides) {
        position[1] += lift_height - shaft_charge_lift_height_;
        pose[13] = position[1];
        moving_geometry_->move_model(handle, pose);
    }
    if (!shaft_charge_disarmed_) {
        const bool heating = std::any_of(events.impacts.begin(), events.impacts.end(), [&](const ImpactEvent& hit) {
            return hit.shooter == 0 && (hit.weapon == 0x4e || hit.weapon == 0x4f) &&
                   (hit.placement == handle || length(hit.point - position) < .18f);
        });
        shaft_charge_heat_ = std::max(0.0f, shaft_charge_heat_ + (heating ? 1.0f : -.5f) * frames);
        if (shaft_charge_heat_ >= 48) {
            shaft_charge_disarmed_ = true;
            sounds_.push_back({{0x5dd, position, true}});
        } else {
            shaft_charge_remaining_ -= frames;
            if (shaft_charge_remaining_ <= 0) {
                moving_geometry_->set_model_enabled(handle, false);
                weapons_.explode_at(position, weapons_.table().weapon(0x3b), -1);
                fail_mission(0x04000034);
                return;
            }
        }
    }
    // The disarmed satchel stays on the deck as the original display scrambles.
    shaft_charge_display_frames_ += shaft_charge_disarmed_ ? frames : 0.0f;
    script_models_.push_back({ref->chunk, ref->model, 0, pose});
    const int number = shaft_charge_disarmed_
        ? (int(shaft_charge_display_frames_ / 6.0f) * 37 + 61) % 100
        : int(std::ceil(shaft_charge_remaining_ / FrameTiming::kReferenceHz));
    for (int index = 0; index < 2; ++index) {
        const auto digit = character_bank_->find_model(0x02000791 + (index == 0 ? number / 10 : number % 10));
        if (!digit || digit->chunk >= level_.chunks().size() ||
            level_.chunks()[digit->chunk].entry.hash != character_bank_->chunks()[digit->chunk].entry.hash) continue;
        Mat4 display = identity();
        display[12] = index == 0 ? -.077f : -.026f;
        display[13] = .103f;
        display[14] = .002f;
        script_models_.push_back({digit->chunk, digit->model, 0, mul(pose, display)});
    }
}

void MissionSystem::update_space_station(const WeaponEvents& events, FrameTiming timing) {
    if (state_ != State::Playing) return;
    if (space_laser_overload_ && channel(space_laser_overload_->start)) {
        auto& overload = *space_laser_overload_;
        overload.delay -= timing.rec();
        if (overload.delay <= 0) {
            play_script(overload.script);
            space_laser_overload_.reset();
        }
    }
    using State = SpaceMissile::State;
    for (std::size_t index = 0; index < space_missiles_.size(); ++index) {
        auto& missile = space_missiles_[index];
        if (missile.deploy == 0 || missile.state == State::Resolved) continue;
        if (SpObjects::sp_generic_script_players(level_id_)) {
            missile.delay -= missile.state == State::Idle && channel(missile.start) ? timing.rec() : 0.0f;
            update_space_missile(index);
            continue;
        }
        const auto& origin = level_.placements()[missile.placement].transform;
        if (missile.state == State::Idle) {
            if (!channel(missile.start)) continue;
            missile.delay -= timing.rec();
            if (missile.delay > 0) continue;
            missile.flight = play_script(missile.deploy, false, origin);
            missile.state = State::Deploying;
        }
        if (missile.state == State::Deploying) {
            if (!missile.mechanism && missile.coupling && channel(std::uint16_t(31 + index)))
                missile.mechanism = play_script(missile.coupling, false, origin);
            if (missile.target && missile.mechanism && missile.mechanism->staged() &&
                std::ranges::any_of(events.impacts, [&](const ImpactEvent& hit) {
                    return hit.shooter == 0 && hit.placement == *missile.target &&
                        (hit.weapon == 50 || hit.weapon == 51);
                })) {
                ++missile.hits;
                missile.mechanism->resume();
            }
            const bool disabled = missile.hits == kSpaceCouplingHits;
            if (!disabled && missile.flight && missile.flight->time() < missile.flight->duration()) continue;
            if (missile.flight) missile.flight->stop();
            if (index == 3) {  // Bay four's deployment timer starts a separate visual track.
                for (auto& script : players_)
                    if (script->id() == 0x06000928 && script->playing()) script->stop();
            }
            if (!disabled && missile.mechanism) missile.mechanism->stop();
            missile.flight = play_script(disabled ? missile.divert : missile.launch, false, origin);
            missile.state = State::Resolving;
        }
        if (missile.flight && missile.flight->time() < missile.flight->duration()) continue;
        missile.state = State::Resolved;
        if (missile.hits == kSpaceCouplingHits) {
            set_channel(missile.disabled_result, 1);
        } else {
            set_channel(missile.launch_result, 1);
            fail_mission(0x0200005a);
        }
    }
}

void MissionSystem::update_space_missile(std::size_t index) {
    // SpaceMissile_Update (0x1aa118). State 0 waits for the start channel and then for the delay;
    // state 1 runs the deploy script until it holds (event 3 on its last frame); state 2 reads the
    // channel numbered by the bay (1 to 8), which the bay's coupling script turns on at its frame 682
    // once its three holds have been shot through, and plays the divert script if it is on, the
    // launch script if not; state 3 runs that to its end and writes the result channel.
    using State = SpaceMissile::State;
    auto& missile = space_missiles_[index];
    const auto& origin = level_.placements()[missile.placement].transform;
    if (missile.state == State::Idle) {
        // Create_SpaceMissile (0x1a9ef0) loads the deploy script, plays it and updates it once, and
        // state 0 never updates it again: the bay and its missile stand at the script's first frame
        // until the start channel and the delay let it run (tick() leaves an idle bay's script out).
        if (!missile.flight) missile.flight = play_script(missile.deploy, false, origin, false, 1.0f, true);
        if ((missile.start != 0 && !channel(missile.start)) || missile.delay >= 0) return;
        missile.state = State::Deploying;
        return;
    }
    if (missile.state == State::Deploying) {
        if (missile.flight && !missile.flight->paused()) return;
        missile.diverted = channel(std::uint16_t(index + 1));
        if (missile.flight) missile.flight->stop();
        missile.flight = play_script(missile.diverted ? missile.divert : missile.launch, false, origin);
        missile.state = State::Resolving;
        return;
    }
    if (missile.flight && missile.flight->time() < missile.flight->duration()) return;
    missile.state = State::Resolved;
    if (missile.diverted) {
        set_channel(missile.disabled_result, 1);
    } else {
        set_channel(missile.launch_result, 1);
        fail_mission(0x0200005a);  // kept from the old path: the port's own fail on a launch
    }
}

std::array<std::uint8_t, 10> MissionSystem::space_lamps() const {
    std::array<std::uint8_t, 10> lamps{};
    for (std::size_t index = 0; index < space_missiles_.size(); ++index) {
        const auto& missile = space_missiles_[index];
        if (missile.state == SpaceMissile::State::Deploying) lamps[index] = 1;
        if (missile.state == SpaceMissile::State::Resolving || missile.state == SpaceMissile::State::Resolved)
            lamps[index] = missile.hits == kSpaceCouplingHits || missile.diverted ? 2 : 3;
    }
    return lamps;
}

void MissionSystem::update_script_models(World& world, const WeaponEvents& events) {
    script_models_.clear();
    objects_->append_weapon_drops(script_models_);
    if (escape_copter_) escape_copter_->hull.reset();
    if (!character_bank_) return;
    objects_->append_fuse_models(script_models_, *character_bank_);
    for (auto& [hash, collider] : script_colliders_) collider.active = false;

    Player* player = world.player(0);
    if (level_id_ == 0x07000014) {
        for (const auto& anchor : objects_->script_players()) {
            if (anchor.hash != 0x06000a3b || !anchor.started || !anchor.staged) continue;
            objects_->hide_placement(anchor.placement);
            const auto& placed = level_.placements()[anchor.placement];
            if (placed.instance != 266 || anchor.staged->time() < 38 || !player ||
                !player->alive() || !player->enabled()) continue;
            const Vec3 hinge{placed.transform[12], placed.transform[13], placed.transform[14]};
            const Vec3 offset = player->pos - hinge;
            // The room cel extends its floor over the crawlspace exit. Cross
            // below that lip once Bond reaches the opened hatch from above.
            if (std::abs(offset[0]) < .48f && offset[1] > .45f && offset[1] < 1.35f &&
                offset[2] > -.50f && offset[2] < -.12f) {
                Vec3 below = player->pos;
                below[1] = hinge[1] - .28f;
                player->enable_at(below, player->yaw);
                player->settled_pos = below;
            }
        }
    }
    std::optional<std::size_t> support;
    if (player && player->enabled() && player->jump_state == 0 &&
        (player->substate == SubState::Walk || player->substate == SubState::Crouch)) {
        const Vec3 feet = player->pos - Vec3{0, player->stand_height, 0};
        const auto hit = moving_geometry_->ray(feet + Vec3{0, .2f, 0}, feet - Vec3{0, .3f, 0}, pick::kIgnoreGhost);
        if (hit && hit->normal[1] > .5f) support = hit->placement;
    }

    const auto move_collider = [&](std::size_t handle, const Mat4& transform) {
        if (support == handle) {
            const Vec3 carried = moving_geometry_->carry_point(handle, transform, player->pos);
            player->settled_pos += carried - player->pos;
            player->pos = carried;
        }
        moving_geometry_->move_model(handle, transform);
    };
    bool gondola_present = false;
    drone::Drone* shuttle_lift_rider = nullptr;
    if (sp_ && level_id_ == 0x07000016) {
        const auto& drones = sp_->sp_drones();
        const auto rider = std::ranges::find_if(drones, [](drone::Drone* d) {
            return d->alive() && sp::sx(*d).static_index == 287;
        });
        if (rider != drones.end()) {
            shuttle_lift_rider = *rider;
            shuttle_lift_rider->riding_scripted_platform = false;
            shuttle_lift_rider->platform_holds_ai = true;
        }
    }
    const auto& chunks = level_.chunks();
    for (auto& missile : space_missiles_) missile.target.reset();
    for (std::size_t i = 0; i < players_.size(); ++i) {
        const auto& script = players_[i];
        const bool gondola = script->id() == 0x0600004c;
        const bool shuttle_lift = level_id_ == 0x07000016 && script->id() == kShuttleBayLift;
        for (const auto& entity : script->entities()) {
            SpaceMissile* coupling = nullptr;
            // On the generic path the coupling's hit mesh is an ordinary script solid (still not drawn).
            const bool hit_mesh = level_id_ == kSpaceStation && entity.hash == kSpaceCouplingCollider &&
                                  SpObjects::sp_generic_script_players(level_id_);
            if (level_id_ == kSpaceStation && entity.hash == kSpaceCouplingCollider && !hit_mesh) {
                auto found = std::ranges::find_if(space_missiles_, [&](const SpaceMissile& m) {
                    return m.mechanism == script.get() && m.state == SpaceMissile::State::Deploying;
                });
                if (found == space_missiles_.end()) continue;
                coupling = &*found;
            }
            const bool descending_car = shuttle_lift && entity.stream < kShuttleBayLiftReplacementStream;
            // After the final scene, the original keeps the replacement car at the upper landing.
            if (descending_car && channel(27)) continue;
            if (descending_car && entity.stream == 1 && shuttle_lift_rider && script->time() > 0) {
                constexpr float deck_y = -1.865f;
                auto& rider = *shuttle_lift_rider;
                rider.pos = transform_point(entity.transform, {-.027f, deck_y, -.069f}) +
                            Vec3{0, rider.stand_height, 0};
                rider.velocity = rider.fall_velocity = {};
                rider.on_ground = true;
                // Let the channel-gated state run while hidden so it can release the rider.
                rider.riding_scripted_platform = !rider.hidden;
            }
            if (gondola && entity.stream == 20 &&
                (entity.hash == 0x0200037a || entity.hash == 0x02000431)) {
                // The intact and damaged shells share the same deck, but swap collision models
                // during the stop. Keep one support attached to the cabin through that swap.
                constexpr float deck_y = -5.58f;
                gondola_present = true;
                if (!gondola_floor_handle_) {
                    gondola_floor_handle_ = level_.placements().size() + 1;
                    moving_geometry_->add_floor(*gondola_floor_handle_, entity.transform,
                                                {-1.49f, deck_y, -2.06f}, {1.49f, deck_y, 2.06f});
                } else {
                    move_collider(*gondola_floor_handle_, entity.transform);
                }
                if (sp_) {
                    for (drone::Drone* d : sp_->sp_drones()) {
                        if (!d->alive() || d->skin_hash != 0x0500003b) continue; // Zoe
                        // She keeps her own state machine on the ride: NDrone2_ControlDTYPE_Zoe runs
                        // ControlSTANDARD every frame and behaviour bit 0x40 keeps her from walking off.
                        d->riding_scripted_platform = true;
                        d->pos = transform_point(entity.transform, {-.86f, deck_y, .7f}) +
                                 Vec3{0, d->stand_height, 0};
                        d->velocity = d->fall_velocity = {};
                        d->on_ground = true;
                        if (!script->staged() && !channel(155)) set_channel(155, 1);
                        break;
                    }
                }
            }
            const bool pickup = entity.kind == 0xf0;
            const bool destructible = gondola && entity.kind == 0xe1;
            const bool glass = gondola && entity.kind == 0x20;
            const bool action_trigger = level_id_ == 0x0700000b && script->id() == 0x06000035 &&
                entity.kind == 0xea && (entity.params[1] & 4) != 0;
            if (entity.hash == 0 || (entity.kind >= 0xe0 && !pickup && !destructible && !action_trigger)) continue;
            const auto ref = character_bank_->find_model(entity.hash);
            if (!ref || ref->chunk >= chunks.size() || ref->model >= chunks[ref->chunk].chunk.models.size() ||
                chunks[ref->chunk].entry.hash != character_bank_->chunks()[ref->chunk].entry.hash) continue;
            if (action_trigger) {
                const auto& mesh = level_.mesh(ref->chunk, ref->model);
                const auto center = transform_point(entity.transform, (mesh.bbox_min + mesh.bbox_max) * .5f);
                const float reach = length(mesh.bbox_max - mesh.bbox_min) * .5f;
                objects_->add_script_action_trigger(std::uint16_t(entity.params[0]), center, reach);
                continue;
            }
            const auto& model = chunks[ref->chunk].chunk.models[ref->model];
            if (!pickup && entity.kind != 0x2f && std::any_of(level_.placements().begin(), level_.placements().end(), [&](const Placement& p) {
                    const auto flags = level_.map()->chunk.statics[p.instance].flags;
                    const bool script_template = (flags & 0xa000) == 0x2000;
                    return !script_template && p.chunk == ref->chunk && p.model == ref->model;
                })) continue; // SpObjects owns the override for placed models
            if (pickup) {
                const auto key = std::tuple{i, entity.stream, entity.hash};
                const auto& args = entity.params;
                if (collected_script_pickups_.contains(key) || (args[0] == 4 && args[3] && channel(args[3]))) continue;
                const auto& mesh = level_.mesh(ref->chunk, ref->model);
                const Vec3 spot = transform_point(entity.transform, (mesh.bbox_min + mesh.bbox_max) * .5f);
                if (player && player->enabled() && player->alive() && length(player->pos - spot) < 1.5f &&
                    world.collision().line_of_sight(player->eye(), spot, pick::kIgnoreGhost) &&
                    moving_geometry_->line_of_sight(player->eye(), spot, pick::kIgnoreGhost)) {
                    const auto id = int(args[1]);
                    const auto amount = int(args[2]);
                    bool taken = false;
                    if (args[0] == 0 && id > 0 && id < WeaponTable::kWeaponCount)
                        taken = weapons_.give_weapon(0, weapons_.table().upgrade(id), amount);
                    if (args[0] == 1) taken = weapons_.give_ammo(0, id, amount);
                    if (args[0] == 2 || args[0] == 4) taken = true;  // key/mission item or channel-only pickup
                    if (taken) {
                        collected_script_pickups_.insert(key);
                        if (args[3] != 0) set_channel(std::uint16_t(args[3]), 1);
                        sounds_.push_back({{args[4] == 0xffff || args[4] == 0 ? 245u : args[4], spot, false}});
                        continue;
                    }
                }
            }
            std::size_t rendered_model = ref->model;
            std::optional<float> health;
            if (glass || destructible) {
                health = float(entity.params[glass ? 1 : 3]);
                const auto original = script_colliders_.find({i, entity.stream, ref->chunk, ref->model});
                if (original != script_colliders_.end() && original->second.health) {
                    float& hp = *original->second.health;
                    for (const ImpactEvent& impact : events.impacts) {
                        if (impact.on_body || impact.placement != original->second.handle ||
                            impact.weapon < 0 || impact.weapon >= WeaponTable::kWeaponCount) continue;
                        const auto& weapon = weapons_.table().weapon(impact.weapon);
                        if ((weapon.class_flags & 0xf8) != 0) hp -= weapon.damage;
                    }
                    if (hp < 0 || (destructible && entity.params[1] != 0 && channel(std::uint16_t(entity.params[1])))) {
                        hp = -1;
                        if (model.linked_lod < 0) continue;
                        rendered_model = std::size_t(model.linked_lod);
                        if (rendered_model >= chunks[ref->chunk].chunk.models.size()) continue;
                        health.reset();
                    }
                }
            }
            // The key track's opacity (obj+262 in the original). The port has no blended draw for
            // these, so an object is left out only while it is fully transparent.
            if (!coupling && !hit_mesh && entity.alpha != 0)
                script_models_.push_back({ref->chunk, rendered_model, 0, entity.transform});
            if (level_id_ == kSpaceStation && (entity.hash == 0x020007f9 || entity.hash == 0x0200098b) &&
                std::ranges::any_of(space_missiles_, [&](const SpaceMissile& missile) {
                    return missile.mechanism && missile.mechanism->time() >= kSpaceCouplingOpen &&
                        (missile.flight == script.get() || (missile.deploy == 0x06000a30 && script->id() == 0x06000928));
                })) continue;  // The hatch's closed collision shell covers the exposed coupling.
            if (chunks[ref->chunk].chunk.models[rendered_model].collision.empty() ||
                (entity.kind != 0x31 && entity.kind != 0x20 && entity.kind != 0x2f && !destructible)) continue;

            const auto handle = level_.placements().size() + 2 + script_colliders_.size();
            auto [it, added] = script_colliders_.try_emplace({i, entity.stream, ref->chunk, rendered_model},
                                                            ScriptCollider{handle, false, health});
            auto& collider = it->second;
            if (collider.active) continue;
            collider.active = true;
            if (added) moving_geometry_->add_model(level_, collider.handle, ref->chunk, rendered_model, entity.transform);
            else move_collider(collider.handle, entity.transform);
            moving_geometry_->set_model_enabled(collider.handle, true);
            if (coupling) coupling->target = collider.handle;
            if (escape_copter_ && script.get() == escape_copter_->flight && entity.hash == escape_copter_->hull_model)
                escape_copter_->hull = EscapeCopter::Hull{collider.handle, script_models_.back()};
        }
    }
    if (gondola_floor_handle_) {
        moving_geometry_->set_model_enabled(*gondola_floor_handle_, gondola_present);
        if (!gondola_present && sp_)
            for (drone::Drone* d : sp_->sp_drones()) d->riding_scripted_platform = false;
    }
    for (const auto& [hash, collider] : script_colliders_)
        if (!collider.active) moving_geometry_->set_model_enabled(collider.handle, false);
    // SP_Hit / SP_GetHitDamage for generic script players: bullets that struck the script's solids.
    for (SpObjects::ScriptPlayerAnchor& a : objects_->script_players()) {
        if (!a.generic || ((a.flags & 2) == 0 && a.damage_threshold == 0) || !a.info[a.index]) continue;
        for (const auto& [key, collider] : script_colliders_) {
            const std::size_t owner = std::get<0>(key);
            if (!collider.active || owner >= players_.size() || players_[owner].get() != a.info[a.index]) continue;
            for (const ImpactEvent& impact : events.impacts) {
                if (impact.on_body || impact.placement != collider.handle || impact.weapon < 0 ||
                    impact.weapon >= WeaponTable::kWeaponCount) continue;
                if (a.hit_filter == 0 || a.hit_filter == impact.weapon) a.shot = true;
                a.hit_damage += weapons_.table().weapon(impact.weapon).damage;
            }
        }
        // A stream that names a placed model moves that placed object (SpObjects keeps its solid), so a
        // bullet on the placement is a bullet on the script's object: the radio on 07000006.
        for (const auto& entity : a.info[a.index]->entities()) {
            const auto ref = entity.hash != 0 ? character_bank_->find_model(entity.hash) : std::nullopt;
            if (!ref) continue;
            for (const ImpactEvent& impact : events.impacts) {
                if (impact.on_body || impact.placement >= level_.placements().size() || impact.weapon < 0 ||
                    impact.weapon >= WeaponTable::kWeaponCount) continue;
                const Placement& hit = level_.placements()[impact.placement];
                if (hit.chunk != ref->chunk || hit.model != ref->model) continue;
                if (a.hit_filter == 0 || a.hit_filter == impact.weapon) a.shot = true;
                a.hit_damage += weapons_.table().weapon(impact.weapon).damage;
            }
        }
    }
}

CutscenePlayer* MissionSystem::play_script(std::uint32_t hash, bool stage, const Mat4& origin,
                                          bool repeat, float translation_scale, bool generic_holds) {
    for (const auto& [h, bin] : scripts_) {
        if (h != hash) continue;
        auto player = std::make_unique<CutscenePlayer>(&bin, hash, this, character_bank_);
        player->set_origin(origin);
        player->set_repeat(repeat);
        player->set_translation_scale(translation_scale);
        player->set_generic_holds(generic_holds);
        if (stage) player->stage();
        else {
            player->play(false);
            player->tick(0);
        }
        players_.push_back(std::move(player));
        if (!stage) std::printf("mission nis: %08x (%zu streams)\n", hash, bin.scripts.size());
        return players_.back().get();
    }
    std::printf("mission nis: %08x missing!\n", hash);
    return nullptr;
}

Mat4 MissionSystem::script_origin(const SpObjects::ScriptPlayerAnchor& a) const {
    // Both shaft bomb scenes use staging sets in world space. Their marker
    // positions only trigger playback, including the nested digit and FX tracks.
    const bool shaft_bomb_scene = level_id_ == 0x0700004a &&
        (a.hash == 0x060006cf || a.hash == 0x060006d3);
    // These NIS tracks use world-space actors and cameras. The vent and
    // other prop scripts in the same map still use their placement origin.
    const bool countdown_scene = level_id_ == 0x07000014 &&
        (a.hash == 0x06000833 || a.hash == 0x0600062f || a.hash == 0x06000848);
    return shaft_bomb_scene || countdown_scene ? identity() : level_.placements()[a.placement].transform;
}

void MissionSystem::load_script_player(SpObjects::ScriptPlayerAnchor& a) {
    // SP_LoadScript (0x1dbc08): load the current script or set it back to its start, then by mode:
    // 1 plays (state 2), 8 loops (state 6), anything else runs frame 0 and stops (state 1).
    const std::uint16_t mode = a.modes[a.index];
    const bool waits = mode != 1 && mode != 8;
    CutscenePlayer*& info = a.info[a.index];
    a.hash = a.hashes[a.index];
    if (!info) {
        info = play_script(a.hash, waits, script_origin(a), mode == 8, a.translation_scale, true);
    } else {
        info->set_repeat(mode == 8);
        if (waits) info->stage();
        else {
            info->play(false);
            info->tick(0);
        }
    }
    a.staged = info;
    a.state = mode == 1 ? 2 : mode == 8 ? 6 : 1;
    if (info && !waits) {
        a.started = true;
        info->inherit_locks(player_disabled_, drones_disabled_);
    }
}

void MissionSystem::update_script_player(SpObjects::ScriptPlayerAnchor& a, World& world) {
    // SP_Update (0x1dbda8). State 8 is the port's stand-in for the SP_LoadScript call that
    // SP_CreateScriptPlayer makes itself; state 5 is the removed object.
    if (a.state == 5) return;
    // The enable channel (+50) is tested before anything else, Script_Update included, so a player
    // whose channel is off is frozen: its script does not advance and nothing triggers it. The load
    // SP_CreateScriptPlayer makes for every mode but 1 comes before any of that, and SP_LoadScript
    // ends with one Script_Update, so such a player stands at its first frame with its objects made:
    // the missiles on their launchers on 0700001b. Mode 1 loads from SP_Update (state 7), after the
    // test, and so makes nothing until its channel comes on.
    if (a.state == 8) {
        load_script_player(a);
        // Switch_Create with a starting value of 1: clear the first hold and update until the script
        // is held again, so the switch starts posed on.
        if (CutscenePlayer* info = a.info[a.index]; info && a.switch_starts_on) {
            info->tick(0);
            info->unpause();
            for (float left = info->duration() + 1; left > 0 && !info->paused(); --left) info->tick(1);
        }
    }
    const bool shot = std::exchange(a.shot, false);
    const float hit_damage = std::exchange(a.hit_damage, 0.0f);
    if (a.enable_channel != 0 && !channels_.on(a.enable_channel)) return;

    const auto current = [&]() -> CutscenePlayer* { return a.info[a.index]; };
    const auto is_playing = [&] { return current() && current()->playing() && !current()->staged(); };
    const auto unpause = [&] {  // SP_UnPause (0x1dca58)
        a.unpause = true;
        if (current()) current()->unpause();
    };
    const auto play = [&] {  // Script_Play on a loaded script: it carries on from where it stands
        CutscenePlayer* info = current();
        if (!info) return;
        info->set_repeat(a.modes[a.index] == 8);
        if (info->staged()) info->resume();
        info->inherit_locks(player_disabled_, drones_disabled_);
        a.started = true;
        std::printf("mission nis: %08x (resumed)\n", info->id());
    };
    const auto other_hash = [&] { return a.hashes[a.index == 0 ? 1 : 0]; };
    const auto swap_script = [&] {
        a.index = a.index == 0 ? 1 : 0;
        load_script_player(a);
    };

    // SP_Activate (0x1dc338). SpObjects::activate_at already applied its flag and channel tests.
    if (std::exchange(a.action_requested, false)) unpause();

    const bool on = a.trigger_channel != 0 && channels_.on(a.trigger_channel);
    // The five-update lockout after a trigger (+52): no hits for six updates, no Action for five.
    const std::uint64_t since = a.cooldown_from == 0 ? 1000 : frame_ - a.cooldown_from;
    unsigned hits = 0;
    if (since >= 6) hits = (on ? 1u : 0u) | (shot ? 2u : 0u);  // SP_Hit (0x1dc470)
    if (a.unpause && since >= 5) hits |= 4;
    a.unpause = false;
    const bool triggered = (hits & a.flags) != 0;
    bool value = on;  // what a trigger writes back to the channel

    switch (a.state) {
    case 7:
        load_script_player(a);
        break;
    case 6:  // looping, or never loaded
        if (!triggered) break;
        if (current()) current()->unpause();
        if (other_hash() != 0) {
            if (a.info[0]) a.info[0]->stop();
            a.info[0] = nullptr;
            swap_script();
            a.state = 2;
        }
        break;
    case 0: {  // not loaded: a trigger loads and plays
        if (!triggered) break;
        const Player* bond = world.player(0);
        // `Mission_Status` (0x1830d0) must be 0 or 1: once the mission is won or lost nothing new is
        // loaded. That keeps the rooftop's fall scene from starting after the parachute jump has
        // already completed the mission.
        if (!(bond && bond->alive()) || state_ == State::Succeeded || state_ == State::Failed ||
            state_ == State::Done) {
            a.state = 5;
            break;
        }
        load_script_player(a);
        play();
        a.state = 2;
        break;
    }
    case 1:  // posed at frame 0
        if (!triggered) break;
        a.state = 2;
        a.cooldown_from = frame_;
        play();
        value = true;
        break;
    case 2:  // first play
        if ((a.flags & 1) != 0 && on) unpause();
        if (is_playing()) break;
        if (a.remove_after) {
            a.state = 5;
            break;
        }
        if (other_hash() != 0) swap_script();
        a.state = 3;
        break;
    case 3:  // played once
        if (!triggered) break;
        a.state = 4;
        a.cooldown_from = frame_;
        play();
        value = false;
        break;
    case 4:  // second play
        if (is_playing()) break;
        if (other_hash() != 0) swap_script();
        a.state = 1;
        break;
    default:
        break;
    }
    if (a.trigger_channel != 0 && triggered) set_channel(a.trigger_channel, value ? 1 : 0);

    // A held script lets go once enough hit damage has landed on its objects.
    CutscenePlayer* info = current();
    if (!info || !info->paused() || a.damage_threshold == 0 || hit_damage == 0) return;
    a.damage += hit_damage;
    if (a.damage_threshold <= a.damage) {
        unpause();
        a.damage -= a.damage_threshold;
    }
}

void MissionSystem::start_ready_scripts(World& world) {
    // Script-player anchors can start automatically, on their channel, or on Action.
    const Player* bond = world.player(0);
    const bool can_trigger = state_ == State::Playing && bond && bond->alive();
    for (SpObjects::ScriptPlayerAnchor& a : objects_->script_players()) {
        if (a.generic) {
            update_script_player(a, world);
            continue;
        }
        if (a.garage_lift) {
            if (!a.staged && can_trigger) a.staged = play_script(a.hash, true, level_.placements()[a.placement].transform);
            if (!a.staged) continue;
            if (a.action_requested && can_trigger && a.staged->staged()) {
                a.action_requested = false;
                a.staged->resume();
            }
            continue;
        }
        if (a.laser_console) {
            if (!a.staged && can_trigger) a.staged = play_script(a.hash, true, level_.placements()[a.placement].transform);
            if (!a.staged) continue;
            const bool active = channels_.on(a.trigger_channel);
            if (active != a.started) {
                a.started = active;
                if (active) a.staged->resume();
                else a.staged->stage();
            }
            if (active && a.staged->time() >= 31) a.staged->pause();
            continue;
        }
        if (level_id_ == kSpaceStation && a.hash == 0x06000818) {
            if (!a.staged && can_trigger)
                a.staged = play_script(a.hash, true, level_.placements()[a.placement].transform);
            if (a.staged && channels_.on(a.trigger_channel) && can_trigger) {
                if (a.staged->time() >= a.staged->duration()) a.staged->stage();
                if (a.staged->staged()) a.staged->resume();
            }
            continue;
        }
        if (a.started) continue;
        if (level_id_ == kSpaceStation && a.hash == 0x060007fd) {
            if (can_trigger && channel(a.trigger_channel) && channel(30)) {
                const auto& placement = level_.placements()[a.placement];
                const auto& anchor = level_.map()->chunk.statics[placement.instance];
                a.started = play_script(anchor.param(1), false, placement.transform) != nullptr;
            }
            continue;
        }
        const Mat4 origin = script_origin(a);
        const bool triggered = channels_.on(a.trigger_channel);
        // Executive-floor mode-1 scripts can pause before their first cue (Script_EventHandler
        // event 3). SP_Update resumes them on the channel when flag 1 is set. In particular,
        // Kiko's warning holds at frame 1 until the terminal files have been retrieved.
        if (level_id_ == 0x0700000b && a.auto_play && (a.flags & 1) != 0 && a.trigger_channel != 0 &&
            (!can_trigger || !triggered)) continue;
        if (a.auto_play || (can_trigger && a.action_requested) || ((can_trigger || a.switch_visual) && triggered)) {
            if (a.action_requested && a.latch_on_action) set_channel(a.trigger_channel, 1);
            a.started = true;
            a.action_requested = false;
            CutscenePlayer* scene = a.staged;
            if (a.staged) {
                a.staged->resume();
                std::printf("mission nis: %08x (resumed)\n", a.hash);
            } else scene = play_script(a.hash, false, origin, a.repeat, a.translation_scale);
            if (scene) scene->inherit_locks(player_disabled_, drones_disabled_);
        } else if (a.preload && !a.staged && can_trigger) {
            a.staged = play_script(a.hash, true, origin);
            if (!a.staged) a.preload = false;
        }
    }
}

void MissionSystem::apply_script_locks(World& world) {
    // Background script players may stay active after the cutscene hands control back.
    const bool lock_player = std::any_of(players_.begin(), players_.end(),
                                         [](const auto& script) { return script->locks_player(); });
    if (Player* player = world.player(0); player && lock_player != player_disabled_) {
        if (lock_player) player->disable();
        else {
            if (player->alive()) {
                if (player_handoff_) {
                    const bool leave_crouched = level_id_ == 0x07000014 && channels_.on(72) && !channels_.on(74);
                    player->enable_at(player_handoff_->position, player_handoff_->yaw,
                                      leave_crouched ? std::optional{SubState::Crouch} : std::nullopt);
                    if (player_handoff_->mode != 0 && level_id_ != 0x0700004a)
                        player->attach_near_script_wall(world.collision());
                } else {
                    player->enable();
                }
            }
            player_handoff_.reset();
        }
        player_disabled_ = lock_player;
    }
    const bool lock_drones = std::any_of(players_.begin(), players_.end(),
                                         [](const auto& script) { return script->locks_drones(); });
    if (lock_drones != drones_disabled_) {
        enable_drones(!lock_drones);
        drones_disabled_ = lock_drones;
    }
}

void MissionSystem::tick(World& world, FrameTiming timing) {
    ++frame_;
    objects_->update_mounted_gun(world, weapons_, timing, state_ == State::Playing && !player_disabled_);
    stats_.frames++;
    // Import drone-side writes (spawner completion, deaths, mission states) before evaluating.
    if (sp_) {
        for (int i = 0; i < 256; ++i)
            if (!objects_->transient_channel(i) && sp_->channels.on(i)) channels_.set(i, true);
    }
    if (level_id_ == 0x07000014 && !channels_.on(71) && channels_.on(97)) fail_mission(0x04000032);
    if (sp_ && (level_id_ == 0x07000009 || level_id_ == 0x0700000a || level_id_ == 0x07000014)) {
        const auto& guards = sp_->sp_drones();
        const bool pending_alarm = std::any_of(guards.begin(), guards.end(), [](const drone::Drone* guard) {
            return guard->alive() && !guard->hidden &&
                   (guard->state() == sp::st::kStRunToAlarm || guard->state() == sp::st::kStPressAlarm);
        });
        if (pending_alarm) music(audio::music_event::kAlert, audio::music_event::kPendingGuardAlarm);
    }
    // Mission_MonitorObjectives (0x182b58): channel 96 is the protected
    // civilian death signal, including Mayhew's authored death channel.
    if (channels_.on(sp::kProtectedCivilianDeathChannel)) fail_mission(0x04000034);
    if (state_ == State::Playing) {
        objects_->register_photos(weapons_.events());
        for (const auto& use : weapons_.events().q_worm_uses) {
            if (const auto channel = objects_->q_worm_target(use.from, use.to))
                set_channel(channel, 1);
        }
    }
    start_ready_scripts(world);
    if (std::uint32_t movie = objects_->take_movie()) play_script(movie);
    if (std::uint32_t dest = objects_->take_load_level()) {
        if (state_ != State::Failed && state_ != State::Done) {
            pending_level_ = dest;
            music(3, 1);  // kLevelExit (`Trigger_Activate`)
            ram_save();  // `Player_RamSave`: snapshot slot 0 for the next level
        }
    }
    const float frames = timing.mul();  // 60 Hz frames this tick (2.0 at 30 Hz)
    // Scripts of generic players whose enable channel is off stand still (see update_script_player).
    std::vector<const CutscenePlayer*> frozen;
    for (const auto& a : objects_->script_players())
        if (a.generic && a.state != 5 && a.enable_channel != 0 && !channels_.on(a.enable_channel) && a.info[a.index])
            frozen.push_back(a.info[a.index]);
    for (const auto& missile : space_missiles_)
        if (missile.state == SpaceMissile::State::Idle && missile.flight) frozen.push_back(missile.flight);
    for (auto& p : players_) {
        if (std::ranges::find(frozen, p.get()) != frozen.end()) continue;
        // Channel 98 hands the game to the end-mission page (see below), so scenes stop where they
        // stand: the fall scene keeps its camera and its hold on Bond. [INFERENCE: the original
        // leaves the level on the update after channel 98; nothing was read that runs scripts on.]
        if (channels_.on(kPlayerDeadChannel)) break;
        // On the generic path each lift's own holds (frames 1 and 531) and Action do this.
        const bool garage_lift = level_id_ == 0x07000009 && (p->id() == 0x0600007d || p->id() == 0x0600007e) &&
                                 !SpObjects::sp_generic_script_players(level_id_);
        const bool shaft_lift = level_id_ == 0x0700004a && p->id() == 0x06000571;
        // On the generic path the lift's own holds (frames 0 and 548) and channel 80 do this.
        const bool shuttle_lift = level_id_ == 0x07000016 && p->id() == kShuttleBayLift &&
                                  !SpObjects::sp_generic_script_players(level_id_);
        if (level_id_ == kSpaceStation) {
            const auto mechanism = std::ranges::find_if(space_missiles_, [&](const SpaceMissile& m) {
                return m.mechanism == p.get() && m.hits < kSpaceCouplingHits;
            });
            if (mechanism != space_missiles_.end()) {
                if (p->playing() && !p->staged()) p->tick_to_hold(frames);
                continue;
            }
        }
        if (garage_lift && !p->staged()) {
            // Event 3 in each lift track holds at the garage landing until Action.
            if (!p->tick_to_hold(frames) && p->time() >= p->duration()) p->stage();
        } else if (shaft_lift && !shaft_charge_disarmed_ && !SpObjects::sp_generic_script_players(level_id_)) {
            // Event 3 holds the car beside the satchel charge until it is disarmed. (Old path only:
            // the script player's own channel, 34, releases the hold on the generic path.)
            p->tick(std::max(0.0f, std::min(frames, p->first_hold() - p->time())));
        } else if (shuttle_lift && !p->staged()) {
            // Event 3 holds both the landed car and the replacement at this cue.
            p->tick(std::max(0.0f, std::min(frames, p->first_hold() - p->time())));
            if (p->time() >= p->first_hold()) p->pause();
        } else if (p->playing()) {
            p->tick(frames);
        }
        if (auto handoff = p->take_handoff(); handoff && player_disabled_) {
            player_handoff_ = handoff;
        }
    }
    // A scene can set the next anchor's channel on its last frame. Start the
    // follow-up before committing a gameplay handoff or releasing the NPCs.
    start_ready_scripts(world);
    update_vision(world, frames);
    // Route object + player queues into the hooks/queues.
    for (const SoundRequest& s : objects_->take_sounds()) {
        Vec3 pos{s.pos[0], s.pos[1], s.pos[2]};
        sounds_.push_back({{s.id, pos, s.positional}});
        if (hooks_.sound) hooks_.sound(s.id, pos, s.positional);
    }
    for (const SpObjects::Text& t : objects_->take_texts()) {
        texts_.push_back({t.label, t.frames, t.type, t.arg_label, t.count});
        if (hooks_.message) hooks_.message(t.label, t.frames, t.type);
    }
    for (std::uint32_t ev : objects_->take_music()) {
        music_.push_back({int(ev), 2});
        if (hooks_.music) hooks_.music(int(ev), 2);
    }
    for (std::size_t i = 0; i < players_.size(); ++i) {
        auto& p = players_[i];
        for (const auto& s : p->take_sounds()) {
            sounds_.push_back({s, s.animation ? 0 : i + 1});
            if (hooks_.sound && s.action == CutscenePlayer::SoundAction::Start)
                hooks_.sound(s.id, s.pos, s.positional);
        }
        for (const auto& l : p->take_lights()) lights_.push_back({l.pos, l.intensity, l.type});
    }
    apply_script_locks(world);
    if (level_id_ == 0x07000016 && state_ == State::Playing && channels_.on(27) &&
        !channels_.on(144) && !player_disabled_) {
        // Kiko's runner normally trips the launch threshold. Keep the retail
        // five-second window if the NPC cannot reach her marker.
        kiko_escape_elapsed_ += frames;
        if (channels_.on(123) || kiko_escape_elapsed_ >= 5 * FrameTiming::kReferenceHz) {
            set_channel(99, 1);
            fail_mission(0x02000059);  // Mission Failed - Kiko Escaped
        }
    }
    if (state_ == State::Playing && channels_.on(kPlayerDeadChannel)) {
        // `Mission_Update` (0x182c60), state 1: channel 98 ends the mission as a death at once:
        // Music_Event(6, 1), state 3, and the next update loads the end-mission page.
        // `Player_HandleDeath` (0x190bb0) sets the channel after the death animation; the fall
        // scenes set it themselves (event 13 in `06000952`, at frame 93 of 100), so Bond never
        // comes back to first person.
        state_ = State::Failed;
        state_timer_ = 0;
        fail_label_ = 0x04000034;
        music(6, 1);
    }
    if (world.player(0) && !world.player(0)->alive() && state_ == State::Playing) {
        state_ = State::Failed;  // `byte_26FCF0` (`Player_CheckForDeath`): fail label 0x04000034
        state_timer_ = 240;
        fail_label_ = 0x04000034;
        music(6, 1);
    }
    if (state_ == State::Playing) monitor_objectives();
    update_state(timing);
    // Poll-based channel watch for headless driver tracing.
    for (int i = 0; i < 256; ++i) {
        const bool on = channels_.on(i);
        if (!watch_init_ || on != (channel_watch_[std::size_t(i)] != 0)) {
            if (watch_init_) channel_log_.push_back({frame_, i, on});
            channel_watch_[std::size_t(i)] = on ? 1 : 0;
        }
    }
    watch_init_ = true;
    // Fade easing toward its target.
    if (fade_ != fade_target_) {
        const float step = fade_rate_ * frames / 60.0f;
        fade_ = (fade_ < fade_target_) ? std::min(fade_target_, fade_ + step) : std::max(fade_target_, fade_ - step);
        if (hooks_.fade) hooks_.fade(fade_);
    }
}

void MissionSystem::monitor_objectives() {
    // `Mission_MonitorObjectives`: every objective's channel feeds the all-set AND; state
    // transitions announce/complete/fail with the original's labels and timings.
    // ST-3's warehouse multiplexer raises channel 100 only after the photo,
    // C5 destruction, and the exit touchplate beyond the door.
    bool all = !entry_.has_later_objectives && (level_id_ != 0x0700000d || channels_.on(100));
    for (Objective& o : objectives_) {
        const bool held = o.def.channel != 0 && channels_.on(int(o.def.channel));
        const bool v19 = o.def.inverted() ? !held : held;
        all = all && v19;
        switch (o.state) {
        case ObjectiveState::Announce:
            texts_.push_back({o.def.label, 300, 2});
            if (hooks_.message) hooks_.message(o.def.label, 300, 2);
            o.state = o.def.inverted() ? ObjectiveState::Monitored : ObjectiveState::DoneShown;
            break;
        case ObjectiveState::WaitSecond:
            if (o.def.channel2 != 0 && o.def.channel2 != 255 && channels_.on(int(o.def.channel2))) {
                texts_.push_back({o.def.label, 300, 2});
                if (hooks_.message) hooks_.message(o.def.label, 300, 2);
                o.state = o.def.inverted() ? ObjectiveState::Monitored : ObjectiveState::DoneShown;
            }
            break;
        case ObjectiveState::Monitored:
            // Inverted-flag objectives hold their channel: clearing it fails the mission
            // ("Mission Failed: <label>"); holding it just feeds the all-set AND below.
            if (!v19) {
                texts_.push_back({o.def.label, 180, 2});
                if (hooks_.message) hooks_.message(o.def.label, 180, 2);
                o.state = ObjectiveState::Failed;
                state_ = State::Failed;
                state_timer_ = 240;
                fail_label_ = o.def.fail_label;
                if (fail_label_ == 0xFFFFFFFF && o.def.channel == 97 &&
                    (level_id_ == 0x07000009 || level_id_ == 0x0700000a))
                    fail_label_ = 0x04000032;  // Tower 1: "The alarm was raised"
                music(7, 1);
            }
            break;
        case ObjectiveState::DoneShown:
            if (v19) o.state = ObjectiveState::Done;
            break;
        case ObjectiveState::Failed:
            if (o.def.fail_label != 0xFFFFFFFF) fail_label_ = o.def.fail_label;
            break;
        case ObjectiveState::Done:
            break;
        }
    }
    if (state_ == State::Failed && fail_label_ == 0) fail_label_ = 0x04000034;
    if (all && state_ == State::Playing) {
        music(8, 1);  // every objective channel holds: mission complete
        state_ = State::Succeeded;
        state_timer_ = 240;  // 4 s at 60 Hz like the original's TimeOut
        texts_.push_back({0x02000006, 240, 3});
        if (hooks_.message) hooks_.message(0x02000006, 240, 3);
    }
}

void MissionSystem::update_state(FrameTiming timing) {
    if (state_ == State::Succeeded || state_ == State::Failed) {
        state_timer_ -= timing.mul();
        if (state_timer_ <= 0) state_ = State::Done;
    }
    if (state_ == State::Failed && state_timer_ <= 0) {
        pending_level_ = mission_fail_destination(level_id_);
    }
}

std::optional<CutscenePlayer::Camera> MissionSystem::script_camera() const {
    for (const auto& p : players_) {
        if (auto cam = p->camera()) return cam;
    }
    return std::nullopt;
}

const CutscenePlayer* MissionSystem::skippable_cutscene() const {
    for (const auto& scene : players_) {
        if (scene->camera()) return scene->locks_player() ? scene.get() : nullptr;
    }
    return nullptr;
}

void MissionSystem::finish_cutscene(World& world, CutscenePlayer& scene, FrameTiming timing) {
    fast_forwarding_ = true;
    scene.finish(timing.mul());
    fast_forwarding_ = false;
    if (auto handoff = scene.take_handoff(); handoff && player_disabled_) player_handoff_ = handoff;
    fade_ = fade_target_;
    start_ready_scripts(world);
    apply_script_locks(world);
}

void MissionSystem::skip_cutscene(World& world, FrameTiming timing) {
    const auto* active = skippable_cutscene();
    if (!active) return;
    for (const auto& scene : players_) {
        if (scene.get() != active) continue;
        std::printf("mission skip: %08x\n", scene->id());
        finish_cutscene(world, *scene, timing);
        return;
    }
}

void MissionSystem::finish_checkpoint_scene(World& world, std::uint32_t hash, FrameTiming timing) {
    // A generic looping player has no end to run to: it loads its loop itself and its channel,
    // which the checkpoint presets, lets it go (the Q-Worm screen 060008c0 on 07000011).
    for (const auto& anchor : objects_->script_players())
        if (anchor.generic && anchor.hashes[0] == hash && anchor.modes[0] == 8) return;
    Mat4 origin = identity();
    for (auto& anchor : objects_->script_players()) {
        if (anchor.hash != hash) continue;
        anchor.started = true;
        origin = level_.placements()[anchor.placement].transform;
    }
    const auto active = std::find_if(players_.begin(), players_.end(), [hash](const auto& scene) {
        return scene->id() == hash && (scene->playing() || scene->staged());
    });
    CutscenePlayer* scene = active == players_.end() ? play_script(hash, false, origin) : active->get();
    for (auto& anchor : objects_->script_players()) {
        // A generic player picks the finished scene up as its first play.
        if (!anchor.generic || anchor.hash != hash || !scene) continue;
        anchor.info[anchor.index] = anchor.staged = scene;
        anchor.state = 2;
    }
    if (scene) {
        if (scene->staged()) scene->resume();
        apply_script_locks(world);
        finish_cutscene(world, *scene, timing);
    }
}

const std::vector<Mover>& MissionSystem::movers() const { return objects_->movers(); }
const std::vector<SpObjects::DrawOverride>& MissionSystem::draws() const { return objects_->draws(); }
const std::vector<std::size_t>& MissionSystem::hides() const { return objects_->hides(); }

std::vector<CutscenePlayer::ActorPose> MissionSystem::script_actors() const {
    std::vector<CutscenePlayer::ActorPose> actors;
    for (const auto& script : players_) {
        const auto poses = script->actors();
        actors.insert(actors.end(), poses.begin(), poses.end());
    }
    if (parked_truck_pose_ && std::none_of(actors.begin(), actors.end(), [&](const auto& actor) {
            return actor.skin == parked_truck_pose_->skin;
        })) actors.push_back(*parked_truck_pose_);
    return actors;
}

std::vector<CutscenePlayer::Sprite> MissionSystem::script_sprites() const {
    std::vector<CutscenePlayer::Sprite> sprites;
    for (const auto& script : players_) {
        const auto active = script->sprites();
        sprites.insert(sprites.end(), active.begin(), active.end());
    }
    return sprites;
}

std::vector<MissionSystem::Sound> MissionSystem::take_sounds() {
    std::vector<Sound> out;
    out.swap(sounds_);
    return out;
}

std::vector<MissionSystem::Text> MissionSystem::take_texts() {
    std::vector<Text> out;
    out.swap(texts_);
    return out;
}

std::vector<MissionSystem::Music> MissionSystem::take_music() {
    std::vector<Music> out;
    out.swap(music_);
    return out;
}

std::vector<MissionSystem::Spawn> MissionSystem::take_spawns() {
    std::vector<Spawn> out;
    out.swap(spawns_);
    return out;
}

std::vector<MissionSystem::Light> MissionSystem::take_lights() {
    std::vector<Light> out;
    out.swap(lights_);
    return out;
}

std::vector<MissionSystem::ChannelEvent> MissionSystem::take_channel_log() {
    std::vector<ChannelEvent> out;
    out.swap(channel_log_);
    return out;
}

std::vector<MissionSystem::ObjectiveInfo> MissionSystem::objectives() const {
    std::vector<ObjectiveInfo> out;
    for (const Objective& o : objectives_) out.push_back({o.def, o.state});
    return out;
}

std::uint64_t MissionSystem::kills() const { return sp_ ? sp_->stats.deaths : 0; }

bool MissionSystem::channel(std::uint16_t ch) const { return channels_.on(int(ch)); }

void MissionSystem::set_channel(std::uint16_t ch, std::uint8_t value) {
    channels_.set(ch, value != 0);
    if (sp_) sp_->channels.set(ch, value != 0);
}

void MissionSystem::spawn_drone(const std::array<float, 3>& pos, const std::uint32_t args[4]) {
    Spawn s;
    s.pos = pos;
    s.args[0] = args[0];
    s.args[1] = args[1];
    s.args[2] = args[2];
    s.args[3] = args[3];
    spawns_.push_back(s);
    if (hooks_.spawn_drone) hooks_.spawn_drone(pos, args);
}

void MissionSystem::enable_drones(bool enable) {
    if (!sp_) return;  // `Drone_EnableAll`: without Bots there is nothing to freeze
    for (drone::Drone* d : sp_->sp_drones()) {
        if (!d) continue;
        if (enable) {
            // The opening scene can suspend fresh placements before Global ENTER
            // sends their channel-gated enemies to WaitSwitch. That state owns their visibility.
            if (d->smi.cur != drone::kStateWaitSwitch &&
                std::find(suspended_drones_.begin(), suspended_drones_.end(), d->id) != suspended_drones_.end())
                sp::enable_drone(*d, true);
        } else if (!d->ghost && !d->hidden) {
            suspended_drones_.push_back(d->id);
            sp::enable_drone(*d, false);
        }
    }
    if (enable) suspended_drones_.clear();
}

void MissionSystem::break_near(const std::array<float, 3>& pos) { objects_->break_near(pos); }

void MissionSystem::set_link_byte(const std::array<float, 3>& pos, std::uint8_t value) {
    objects_->set_link_byte(pos, value);
}

void MissionSystem::load_level(std::uint32_t id) {
    if (level_id_ == 0x0700004a && id == 0x0720004a) {
        // The shaft finale uses a special reset-map target. The disc's next
        // gameplay archive is the Phoenix Fire lobby.
        id = 0x07000013;
    }
    // A script-driven section change hands off like a load point does.
    if (const auto handoff = section_handoffs_.find(id); handoff != section_handoffs_.end()) {
        set_channel(handoff->second, 1);
        script_exit_channel_ = handoff->second;
    }
    pending_level_ = id;
}

void MissionSystem::set_scriptcam(std::uint32_t id) { scriptcam_ = id; }

void MissionSystem::camera_mode(std::uint32_t mode) { (void)mode; }  // `Player_Cam2Mode`: HUD-side

void MissionSystem::fail_mission(std::uint32_t label) {
    if (state_ != State::Playing) return;
    state_ = State::Failed;
    state_timer_ = 240;
    fail_label_ = label;
    pending_level_ = 0;
    texts_.push_back({0x02000007, 240, 3});   // Mission Fail
    music(6, 1);
}

void MissionSystem::ram_save() {
    // `Player_RamSave`: snapshot slot 0 for the next level (carried by the frontend).
    carried_inventory_ = ram_save(0);
}

void MissionSystem::text(std::uint32_t label, std::uint16_t frames) {
    if (fast_forwarding_) return;
    texts_.push_back({label, int(frames), 4});
    if (hooks_.message) hooks_.message(label, int(frames), 4);
}


void MissionSystem::fade(float seconds) {
    // `Camera_SetFade(4, 255, 0, -t)`: positive data fades out, negative fades in [INFERENCE].
    if (seconds > 0) {
        fade_target_ = 1.0f;
        fade_rate_ = 1.0f / seconds;
    } else if (seconds < 0) {
        fade_target_ = 0.0f;
        fade_rate_ = 1.0f / (-seconds);
    }
    if (hooks_.fade) hooks_.fade(fade_target_);
}

void MissionSystem::music(std::uint32_t id, std::int32_t value) {
    music_.push_back({int(id), int(value)});
    if (hooks_.music) hooks_.music(int(id), int(value));
}

void MissionSystem::message_callback(std::uint16_t arg, std::uint32_t data) {
    (void)arg;
    (void)data;  // level-specific C callbacks (event 15): no-ops without the EE
}

}  // namespace nf
