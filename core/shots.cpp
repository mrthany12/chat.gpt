#include "includes.h"

Shots g_shots{ };

void Shots::OnShotFire( Player *target, float damage, int bullets, LagRecord *record ) {

	// iterate all bullets in this shot.
	for ( int i{ }; i < bullets; ++i ) {
		// setup new shot data.
		ShotRecord shot;
		shot.m_target = target;
		shot.m_record = record;
		shot.m_resolver_candidate = (target && record) ? record->m_resolver_candidate : -1;
		shot.m_resolver_confidence = (target && record) ? record->m_resolver_confidence : 0.f;
		shot.m_resolver_spotted_age = (target && record) ? record->m_spotted_foot_yaw_age : -1.f;
		shot.m_resolver_source = (target && record) ? record->m_resolver_source : -1;
		shot.m_resolver_cluster_mask = (target && record) ? record->m_resolver_cluster_mask : 0;
		shot.m_resolver_foot_sources = (target && record) ? record->m_resolver_foot_sources : 0;
		shot.m_time = game::TICKS_TO_TIME( g_cl.m_local->m_nTickBase( ) );
		shot.m_lat = g_cl.m_latency;
		shot.m_damage = damage;
		shot.m_pos = g_cl.m_local->GetShootPosition( );

		// we are not shooting manually.
		// and this is the first bullet, only do this once.
		if ( target && i == 0 ) {
			// increment total shots on this player.
			AimPlayer *data = &g_aimbot.m_players[ target->index( ) - 1 ];
			if ( data )
				++data->m_shots;
		}

		// add to tracks.
		m_shots.push_front( shot );
	}

	// no need to keep an insane amount of shots.
	while ( m_shots.size( ) > 128 )
		m_shots.pop_back( );
}

void Shots::OnImpact( IGameEvent *evt ) {
	int        attacker;
	vec3_t     pos, dir, start, end;
	float      time;
	CGameTrace trace;

	// screw this.
	if ( !evt || !g_cl.m_local )
		return;

	// get attacker, if its not us, screw it.
	attacker = g_csgo.m_engine->GetPlayerForUserID( evt->m_keys->FindKey( HASH( "userid" ) )->GetInt( ) );
	if ( attacker != g_csgo.m_engine->GetLocalPlayer( ) )
		return;

	// decode impact coordinates and convert to vec3.
	pos = {
		evt->m_keys->FindKey( HASH( "x" ) )->GetFloat( ),
		evt->m_keys->FindKey( HASH( "y" ) )->GetFloat( ),
		evt->m_keys->FindKey( HASH( "z" ) )->GetFloat( )
	};

	// get prediction time at this point.
	time = game::TICKS_TO_TIME( g_cl.m_local->m_nTickBase( ) );

	// add to visual impacts if we have features that rely on it enabled.
	// todo - dex; need to match shots for this to have proper GetShootPosition, don't really care to do it anymore.
	if ( g_menu.main.visuals.impact_beams.get( ) )
		m_vis_impacts.push_back( { pos, g_cl.m_local->GetShootPosition( ), g_cl.m_local->m_nTickBase( ) } );

	// we did not take a shot yet.
	if ( m_shots.empty( ) )
		return;

	struct ShotMatch_t { float delta; ShotRecord *shot; };
	ShotMatch_t match;
	match.delta = std::numeric_limits< float >::max( );
	match.shot = nullptr;

	// iterate all shots.
	for ( auto &s : m_shots ) {

		// this shot was already matched
		// with a 'bullet_impact' event.
		if ( s.m_matched )
			continue;

		// add the latency to the time when we shot.
		// to predict when we would receive this event.
		float predicted = s.m_time + s.m_lat;

		// get the delta between the current time
		// and the predicted arrival time of the shot.
		float delta = std::abs( time - predicted );

		// fuck this.
		if ( delta > 1.f )
			continue;

		// store this shot as being the best for now.
		if ( delta < match.delta ) {
			match.delta = delta;
			match.shot = &s;
		}
	}

	// no valid shotrecord was found.
	ShotRecord *shot = match.shot;
	if ( !shot )
		return;

	// this shot was matched.
	shot->m_matched = true;
	shot->m_impact_time = time;

	// create new impact instance that we can match with a player hurt.
	ImpactRecord impact;
	impact.m_shot = shot;
	impact.m_tick = g_cl.m_local->m_nTickBase( );
	impact.m_pos = pos;

	//g_cl.print( "imp %x time: %f lat: %f dmg: %f\n", shot->m_record, shot->m_time, shot->m_lat, shot->m_damage );

	// add to track.
	m_impacts.push_front( impact );

	// no need to keep an insane amount of impacts.
	while ( m_impacts.size( ) > 128 )
		m_impacts.pop_back( );

	// nospread mode.
	if ( g_menu.main.config.mode.get( ) == 1 )
		return;

	// A hurt event may arrive before this impact event; do not score that shot as a miss.
	if (shot->m_resolver_hit_recorded)
		return;

	// Compare the impact ray against the stored pose; a miss may remain ambiguous.
	Player *target = shot->m_target;
	if ( !target )
		return;

	// not gonna bother anymore.
	if ( !target->alive( ) )
		return;

	AimPlayer *data = &g_aimbot.m_players[ target->index( ) - 1 ];
	if ( !data )
		return;

	// The historical record may no longer be available.
	if ( !shot->m_record || !shot->m_record->m_bones )
		return;

	// we are going to alter this player.
	// store all his og data.
	BackupRecord backup;
	backup.store( target );

	// write historical matrix of the time that we shot
	// into the games bone cache, so we can trace against it.
	shot->m_record->cache( );

	// start position of trace is where we took the shot.
	start = shot->m_pos;

	// the impact pos contains the spread from the server
	// which is generated with the server seed, so this is where the bullet
	// actually went, compute the direction of this from where the shot landed
	// and from where we actually took the shot.
	dir = ( pos - start ).normalized( );

	// get end pos by extending direction forward.
	// todo; to do this properly should save the weapon range at the moment of the shot, cba..
	end = start + ( dir * 8192.f );

	// intersect our historical matrix with the path the shot took.
	g_csgo.m_engine_trace->ClipRayToEntity( Ray( start, end ), MASK_SHOT, target, &trace );

	// An impact without player_hurt is not proof of a resolver miss. It may be
	// spread, a wall, or event ordering. Count it as ambiguous so exploration can
	// move to another candidate without poisoning the confirmed hit-rate.
	const bool pose_intersected = trace.m_entity && trace.m_entity->IsPlayer() && trace.m_entity == target;
	shot->m_resolver_pose_checked = true;
	shot->m_resolver_pose_intersected = pose_intersected;
	if (shot->m_resolver_candidate >= 0 && !shot->m_resolver_ambiguous_recorded
		&& !shot->m_resolver_hit_recorded) {
		data->RecordResolverAmbiguous(shot->m_resolver_candidate, shot->m_resolver_cluster_mask);
		shot->m_resolver_ambiguous_recorded = true;
	}

	g_cl.print("SHOT IMPACT target=%d candidate=%d source=%d confidence=%.2f spotted_age=%.2f pose_intersected=%d (awaiting hurt confirmation)\n",
		target->index(), shot->m_resolver_candidate, shot->m_resolver_source,
		shot->m_resolver_confidence, shot->m_resolver_spotted_age,
		pose_intersected ? 1 : 0);

	resolver_debug::Log(tfm::format(
		"SHOT_PENDING target=%d candidate=%d source=%d confidence=%.2f spotted_age=%.2f mode=%d pose_intersected=%d raw_yaw=%.2f resolved_yaw=%.2f impact=(%.1f,%.1f,%.1f)",
		target->index(), shot->m_resolver_candidate, shot->m_resolver_source,
		shot->m_resolver_confidence, shot->m_resolver_spotted_age,
		(int)shot->m_record->m_mode, pose_intersected ? 1 : 0,
		shot->m_record->m_network_eye_angles.y,
		shot->m_record->m_eye_angles.y, pos.x, pos.y, pos.z
	));

	// Do not advance miss counters on impact: player_hurt can arrive later.
	// Shots::Update finalizes eligible pose misses after the event grace period.

	// restore player to his original state.
	backup.restore( target );
}

void Shots::Update() {
	if (!g_cl.m_local)
		return;

	const float now = game::TICKS_TO_TIME(g_cl.m_local->m_nTickBase());
	for (auto& shot : m_shots) {
		if (!shot.m_matched || !shot.m_target || shot.m_resolver_hit_recorded || shot.m_miss_logged)
			continue;

		// Wait briefly for player_hurt, which can arrive after bullet_impact.
		if (now - shot.m_impact_time < 0.25f)
			continue;

		shot.m_miss_logged = true;
		player_info_t info{};
		std::string name = tfm::format("player %d", shot.m_target->index());
		if (g_csgo.m_engine->GetPlayerInfo(shot.m_target->index(), &info))
			name = std::string(info.m_name).substr(0, 24);

		AimPlayer* data = &g_aimbot.m_players[shot.m_target->index() - 1];
		const bool candidate_miss = shot.m_target->alive()
			&& shot.m_record
			&& shot.m_resolver_pose_checked
			&& !shot.m_resolver_pose_intersected;

		if (candidate_miss) {
			// The impact ray missed the exact historical pose used for this shot.
			// Convert the pending ambiguous attempt into a miss only after the hurt
			// event grace period has expired.
			if (shot.m_resolver_candidate >= 0) {
				if (shot.m_resolver_ambiguous_recorded) {
					data->UndoResolverAmbiguous(shot.m_resolver_candidate, shot.m_resolver_cluster_mask);
					shot.m_resolver_ambiguous_recorded = false;
				}
				data->RecordResolverMiss(shot.m_resolver_candidate, shot.m_resolver_cluster_mask);
				shot.m_resolver_miss_recorded = true;
			}

			// Advance legacy miss sequences only after the outcome is finalized.
			switch (shot.m_record->m_mode) {
			case Resolver::Modes::RESOLVE_BODY:
				++data->m_body_index;
				break;
			case Resolver::Modes::RESOLVE_STAND:
				++data->m_stand_index;
				break;
			case Resolver::Modes::RESOLVE_STAND2:
				++data->m_stand_index2;
				break;
			default:
				break;
			}
			++data->m_missed_shots;
			shot.m_legacy_miss_advanced = true;

			g_cl.print("MISS %s (pose miss; candidate=%d source=%d confidence=%.2f)\n",
				name.c_str(), shot.m_resolver_candidate, shot.m_resolver_source,
				shot.m_resolver_confidence);
			resolver_debug::Log(tfm::format(
				"SHOT_MISS target=%d candidate=%d source=%d confidence=%.2f spotted_age=%.2f delay=%.2f pose_intersected=0",
				shot.m_target->index(), shot.m_resolver_candidate, shot.m_resolver_source,
				shot.m_resolver_confidence, shot.m_resolver_spotted_age, now - shot.m_impact_time
			));
		}
		else {
			// No hurt alone is not sufficient evidence against a resolver candidate.
			// Keep the attempt ambiguous when the local pose was intersected, the
			// target is gone, or the historical-pose test was unavailable.
			g_cl.print("MISS %s (unconfirmed; candidate=%d source=%d confidence=%.2f spotted_age=%.2f)\n",
				name.c_str(), shot.m_resolver_candidate, shot.m_resolver_source,
				shot.m_resolver_confidence, shot.m_resolver_spotted_age);
			resolver_debug::Log(tfm::format(
				"SHOT_MISS_UNCONFIRMED target=%d candidate=%d source=%d confidence=%.2f spotted_age=%.2f pose_checked=%d pose_intersected=%d target_alive=%d delay=%.2f",
				shot.m_target->index(), shot.m_resolver_candidate, shot.m_resolver_source,
				shot.m_resolver_confidence, shot.m_resolver_spotted_age,
				shot.m_resolver_pose_checked ? 1 : 0,
				shot.m_resolver_pose_intersected ? 1 : 0,
				shot.m_target->alive() ? 1 : 0, now - shot.m_impact_time
			));
		}
	}
}
void Shots::OnHurt( IGameEvent *evt ) {
	int         attacker, victim, group, hp;
	float       damage;
	std::string name;

	if ( !evt || !g_cl.m_local )
		return;

	attacker = g_csgo.m_engine->GetPlayerForUserID( evt->m_keys->FindKey( HASH( "attacker" ) )->GetInt( ) );
	victim = g_csgo.m_engine->GetPlayerForUserID( evt->m_keys->FindKey( HASH( "userid" ) )->GetInt( ) );

	// skip invalid player indexes.
	// should never happen? world entity could be attacker, or a nade that hits you.
	if ( attacker < 1 || attacker > 64 || victim < 1 || victim > 64 )
		return;

	// we were not the attacker or we hurt ourselves.
	else if ( attacker != g_csgo.m_engine->GetLocalPlayer( ) || victim == g_csgo.m_engine->GetLocalPlayer( ) )
		return;

	// get hitgroup.
	// players that get naded ( DMG_BLAST ) or stabbed seem to be put as HITGROUP_GENERIC.
	group = evt->m_keys->FindKey( HASH( "hitgroup" ) )->GetInt( );

	// invalid hitgroups ( note - dex; HITGROUP_GEAR isn't really invalid, seems to be set for hands and stuff? ).
	if ( group == HITGROUP_GEAR )
		return;

	// get the player that was hurt.
	Player *target = g_csgo.m_entlist->GetClientEntity< Player * >( victim );
	if ( !target )
		return;

	// get player info.
	player_info_t info;
	if ( !g_csgo.m_engine->GetPlayerInfo( victim, &info ) )
		return;

	// get player name;
	name = std::string( info.m_name ).substr( 0, 24 );

	// get damage reported by the server.
	damage = ( float )evt->m_keys->FindKey( HASH( "dmg_health" ) )->GetInt( );

	// get remaining hp.
	hp = evt->m_keys->FindKey( HASH( "health" ) )->GetInt( );

	// Always show confirmed player_hurt events in the game console, even when no shot can be attributed.
	g_cl.print("HIT %s for %.0f damage (%d hp left, hitgroup %d)\n", name.c_str(), damage, hp, group);

	// hitmarker.
	if ( g_menu.main.misc.hitmarker.get( ) ) {
		g_visuals.m_hit_duration = 1.f;
		g_visuals.m_hit_start = g_csgo.m_globals->m_curtime;
		g_visuals.m_hit_end = g_visuals.m_hit_start + g_visuals.m_hit_duration;

		g_csgo.m_sound->EmitAmbientSound( XOR( "buttons/arena_switch_press_02.wav" ), 1.f );
	}

	// print this shit.
	if ( g_menu.main.misc.notifications.get( 1 ) ) {
		std::string out = tfm::format( XOR( "hit %s in the %s for %i (%i remaining)\n" ), name, m_groups[ group ], ( int )damage, hp );
		g_notify.add( out );
	}

	// Generic damage includes grenades and knife events; it does not identify a
	// bullet-angle resolver result, so do not feed it into candidate learning.
	if (group == HITGROUP_GENERIC)
		return;

	// Match confirmed bullet hurts directly against fired shots. This also works
	// when player_hurt is delivered before bullet_impact and no ImpactRecord exists yet.
	AimPlayer* data = &g_aimbot.m_players[target->index() - 1];
	ShotRecord* resolved_shot = nullptr;
	float best_shot_delta = std::numeric_limits<float>::max();
	const float event_time = game::TICKS_TO_TIME(g_cl.m_local->m_nTickBase());
	for (auto& shot : m_shots) {
		if (shot.m_target != target || shot.m_resolver_hit_recorded)
			continue;

		const float delta = std::fabs(event_time - (shot.m_time + shot.m_lat));
		if (delta <= 1.f && delta < best_shot_delta) {
			best_shot_delta = delta;
			resolved_shot = &shot;
		}
	}

	if (resolved_shot) {
		if (resolved_shot->m_resolver_candidate >= 0) {
			if (resolved_shot->m_resolver_miss_recorded) {
				data->UndoResolverMiss(resolved_shot->m_resolver_candidate, resolved_shot->m_resolver_cluster_mask);
				resolved_shot->m_resolver_miss_recorded = false;
			}

			if (resolved_shot->m_resolver_ambiguous_recorded) {
				data->UndoResolverAmbiguous(resolved_shot->m_resolver_candidate, resolved_shot->m_resolver_cluster_mask);
				resolved_shot->m_resolver_ambiguous_recorded = false;
			}

			data->RecordResolverHit(resolved_shot->m_resolver_candidate, resolved_shot->m_resolver_cluster_mask);
		}

		if (resolved_shot->m_legacy_miss_advanced && resolved_shot->m_record) {
			switch (resolved_shot->m_record->m_mode) {
			case Resolver::Modes::RESOLVE_BODY:
				if (data->m_body_index > 0) --data->m_body_index;
				break;
			case Resolver::Modes::RESOLVE_STAND:
				if (data->m_stand_index > 0) --data->m_stand_index;
				break;
			case Resolver::Modes::RESOLVE_STAND2:
				if (data->m_stand_index2 > 0) --data->m_stand_index2;
				break;
			default:
				break;
			}
			resolved_shot->m_legacy_miss_advanced = false;
		}
		resolved_shot->m_resolver_hit_recorded = true;
		data->m_missed_shots = 0;

		resolver_debug::Log(tfm::format(
			"SHOT_HIT target=%d candidate=%d source=%d confidence=%.2f spotted_age=%.2f hitgroup=%d damage=%.1f raw_yaw=%.2f resolved_yaw=%.2f",
			target->index(), resolved_shot->m_resolver_candidate, resolved_shot->m_resolver_source,
			resolved_shot->m_resolver_confidence, resolved_shot->m_resolver_spotted_age,
			group, damage,
			resolved_shot->m_record ? resolved_shot->m_record->m_network_eye_angles.y : 0.f,
			resolved_shot->m_record ? resolved_shot->m_record->m_eye_angles.y : 0.f
		));
	}

	// if we hit a player, mark vis impacts.
	if ( !m_vis_impacts.empty( ) ) {
		for ( auto &i : m_vis_impacts ) {
			if ( i.m_tickbase == g_cl.m_local->m_nTickBase( ) )
				i.m_hit_player = true;
		}
	}

	// no impacts to match.
	if ( m_impacts.empty( ) )
		return;

	ImpactRecord *impact{ nullptr };

	// iterate stored impacts.
	for ( auto &i : m_impacts ) {

		// this impact doesnt match with our current hit.
		if ( i.m_tick != g_cl.m_local->m_nTickBase( ) )
			continue;

		// wrong player.
		if ( i.m_shot->m_target != target )
			continue;

		// shit fond.
		impact = &i;
		break;
	}

	// no impact matched.
	if ( !impact )
		return;

	// setup new data for hit track and push to hit track.
	HitRecord hit;
	hit.m_impact = impact;
	hit.m_group = group;
	hit.m_damage = damage;

	//g_cl.print( "hit %x time: %f lat: %f dmg: %f\n", impact->m_shot->m_record, impact->m_shot->m_time, impact->m_shot->m_lat, impact->m_shot->m_damage );

	m_hits.push_front( hit );

	while ( m_hits.size( ) > 128 )
		m_hits.pop_back( );

	// The resolver sequence is rolled back above only when this specific shot
	// had already been finalized as a miss after the hurt-event grace period.


	// if we hit head
	// shoot at this 5 more times.
	if ( group == HITGROUP_HEAD ) {
		LagRecord *record = hit.m_impact->m_shot->m_record;

		//switch( record->m_mode ) {
		//case Resolver::Modes::RESOLVE_STAND:
		//	data->m_prefer_stand.clear( );
		//	data->m_prefer_stand.push_front( math::NormalizedAngle( record->m_eye_angles.y - record->m_lbyt ) );
		//	break;

		//case Resolver::Modes::RESOLVE_AIR:
		//	if( g_menu.main.config.mode.get( ) == 1 ) {
		//		data->m_prefer_air.clear( );
		//		data->m_prefer_air.push_front( math::NormalizedAngle( record->m_eye_angles.y - record->m_away ) );
		//
		//		g_notify.add( tfm::format( "air hit %f\n", data->m_prefer_air.front( ) ) );
		//	}
		//
		//	break;

		//default:
		//	break;
		//}
	}
}