#include "includes.h"
#include "resolver_scoring.h"
#include <ctime>

namespace resolver_debug {
	void Log(const std::string& message) {
		static bool session_open = false;
		static bool warned = false;

		if (!g_menu.main.aimbot.resolver_file_log.get()) {
			session_open = false;
			return;
		}

		std::error_code ec;
		const std::filesystem::path directory = std::filesystem::current_path(ec);
		if (ec)
			return;

		const std::filesystem::path path = directory / "resolver_debug.txt";
		std::ofstream file(path, std::ios::out | std::ios::app);
		if (!file.is_open()) {
			if (!warned) {
				g_cl.print("resolver file log: could not open %s\n", path.string().c_str());
				warned = true;
			}
			return;
		}

		const auto now = std::chrono::system_clock::now();
		const std::time_t now_time = std::chrono::system_clock::to_time_t(now);
		std::tm local_time{};
		localtime_s(&local_time, &now_time);

		if (!session_open) {
			file << "\n===== Resolver log session =====\n";
			g_cl.print("resolver file log: %s\n", path.string().c_str());
			session_open = true;
			warned = false;
		}

		const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
			now.time_since_epoch()).count() % 1000;
		file << std::put_time(&local_time, "%Y-%m-%d %H:%M:%S")
			<< '.' << std::setw(3) << std::setfill('0') << milliseconds
			<< " | " << message << '\n';
		file.flush();
	}
}

Resolver g_resolver{};

LagRecord* Resolver::FindIdealRecord(AimPlayer* data) {
	if (data->m_records.empty())
		return nullptr;

	// Records are stored newest-first. Prefer the freshest valid network
	// observation instead of jumping back to an older shot/body/walk record.
	for (const auto& it : data->m_records) {
		if (it->dormant() || it->immune() || !it->valid())
			continue;

		return it.get();
	}

	return nullptr;
}

LagRecord* Resolver::FindLastRecord( AimPlayer* data ) {
    LagRecord* current;

	if( data->m_records.empty( ) )
		return nullptr;

	// iterate records in reverse.
	for( auto it = data->m_records.crbegin( ); it != data->m_records.crend( ); ++it ) {
		current = it->get( );

		// if this record is valid.
		// we are done since we iterated in reverse.
		if( current->valid( ) && !current->immune( ) && !current->dormant( ) )
			return current;
	}

	return nullptr;
}

void Resolver::OnBodyUpdate( Player* player, float value ) {
	AimPlayer* data = &g_aimbot.m_players[ player->index( ) - 1 ];

	// set data.
	data->m_old_body = data->m_body;
	data->m_body     = value;
}

float Resolver::GetAwayAngle( LagRecord* record ) {
	float  delta{ std::numeric_limits< float >::max( ) };
	vec3_t pos;
	ang_t  away;

	// other cheats predict you by their own latency.
	// they do this because, then they can put their away angle to exactly
	// where you are on the server at that moment in time.

	// the idea is that you would need to know where they 'saw' you when they created their user-command.
	// lets say you move on your client right now, this would take half of our latency to arrive at the server.
	// the delay between the server and the target client is compensated by themselves already, that is fortunate for us.

	// we have no historical origins.
	// no choice but to use the most recent one.
	//if( g_cl.m_net_pos.empty( ) ) {
		math::VectorAngles( g_cl.m_local->m_vecOrigin( ) - record->m_pred_origin, away );
		return away.y;
	//}

	// half of our rtt.
	// also known as the one-way delay.
	//float owd = ( g_cl.m_latency / 2.f );

	// since our origins are computed here on the client
	// we have to compensate for the delay between our client and the server
	// therefore the OWD should be subtracted from the target time.
	//float target = record->m_pred_time; //- owd;

	// iterate all.
	//for( const auto &net : g_cl.m_net_pos ) {
		// get the delta between this records time context
		// and the target time.
	//	float dt = std::abs( target - net.m_time );

		// the best origin.
	//	if( dt < delta ) {
	//		delta = dt;
	//		pos   = net.m_pos;
	//	}
	//}

	//math::VectorAngles( pos - record->m_pred_origin, away );
	//return away.y;
}

void Resolver::MatchShot( AimPlayer* data, LagRecord* record ) {
	// do not attempt to do this in nospread mode.
	if( g_menu.main.config.mode.get( ) == 1 )
		return;

	float shoot_time = -1.f;

	Weapon* weapon = data->m_player->GetActiveWeapon( );
	if( weapon ) {
		// with logging this time was always one tick behind.
		// so add one tick to the last shoot time.
		shoot_time = weapon->m_fLastShotTime( ) + g_csgo.m_globals->m_interval;
	}

	// this record has a shot on it.
	if( game::TIME_TO_TICKS( shoot_time ) == game::TIME_TO_TICKS( record->m_sim_time ) ) {
		if( record->m_lag <= 2 )
			record->m_shot = true;
		
		// more then 1 choke, cant hit pitch, apply prev pitch.
		else if( data->m_records.size( ) >= 2 ) {
			LagRecord* previous = data->m_records[ 1 ].get( );

			if( previous && !previous->dormant( ) )
				record->m_eye_angles.x = previous->m_eye_angles.x;
		}
	}
}

void Resolver::SetMode( LagRecord* record ) {
	// the resolver has 3 modes to chose from.
	// these modes will vary more under the hood depending on what data we have about the player
	// and what kind of hack vs. hack we are playing (mm/nospread).

	float speed = record->m_anim_velocity.length( );

	// if on ground, moving, and not fakewalking.
	if( ( record->m_resolver_flags & FL_ONGROUND ) && speed > 0.1f && !record->m_fake_walk )
		record->m_mode = Modes::RESOLVE_WALK;

	// if on ground, not moving or fakewalking.
	if( ( record->m_flags & FL_ONGROUND ) && ( speed <= 0.1f || record->m_fake_walk ) )
		record->m_mode = Modes::RESOLVE_STAND;

	// if not on ground.
	else if( !( record->m_flags & FL_ONGROUND ) )
		record->m_mode = Modes::RESOLVE_AIR;
}

void Resolver::ResolveAngles( Player* player, LagRecord* record ) {
	AimPlayer* data = &g_aimbot.m_players[ player->index( ) - 1 ];

	// mark this record if it contains a shot.
	MatchShot( data, record );

	record->m_resolver_candidate = -1;
	record->m_resolver_source = -1;
	record->m_resolver_confidence = 0.f;
	record->m_resolver_cluster_mask = 0;
	record->m_resolver_foot_sources = 0;

	// next up mark this record with a resolver mode that will be used.
	SetMode( record );

	// Prefer a newly observed, substantial network LBY transition while standing.
	// This uses immutable network data; m_body may be changed by legacy resolver paths.
	const bool recent_lby_update =
		record->m_has_angle_history
		&& record->m_lby_updated
		&& record->m_sim_tick_delta > 0
		&& record->m_sim_tick_delta <= 16
		&& std::fabs( record->m_lby_delta ) >= 35.f;

	if ( g_menu.main.aimbot.adaptive_resolver.get()
		&& record->m_mode == Modes::RESOLVE_STAND && recent_lby_update ) {
		record->m_eye_angles.y = record->m_network_body;
		record->m_mode = Modes::RESOLVE_BODY;
		record->m_resolver_candidate = 0;
		data->m_body_update = record->m_anim_time + 1.1f;
		data->m_body_index = 0;
	}

	// if we are in nospread mode, force all players pitches to down.
	// TODO; we should check thei actual pitch and up too, since those are the other 2 possible angles.
	// this should be somehow combined into some iteration that matches with the air angle iteration.
	if( g_menu.main.config.mode.get( ) == 1 )
		record->m_eye_angles.x = 90.f;

	// we arrived here we can do the acutal resolve.
	if( record->m_mode == Modes::RESOLVE_WALK ) 
		ResolveWalk( data, record );

	else if( record->m_mode == Modes::RESOLVE_STAND )
		ResolveStand( data, record );

	else if( record->m_mode == Modes::RESOLVE_AIR )
		ResolveAir( data, record );

	// Keep the legacy result as a baseline, then score stable candidate IDs across
	// WALK, STAND, BODY, STOPPED_MOVING, STAND1 and AIR records.
	const float legacy_yaw = record->m_eye_angles.y;
	if (g_menu.main.config.mode.get() != 1)
		ApplyAdaptiveCandidates(data, record, legacy_yaw);

	// normalize the eye angles, doesn't really matter but its clean.
	math::NormalizeAngle( record->m_eye_angles.y );
}

void Resolver::ApplyAdaptiveCandidates(AimPlayer* data, LagRecord* record, float legacy_yaw) {
	if (!data || !record || !g_menu.main.aimbot.adaptive_resolver.get())
		return;

	LagRecord* previous = data->m_records.size() > 1 ? data->m_records[1].get() : nullptr;
	const bool previous_valid = previous && !previous->dormant()
		&& previous->m_player == data->m_player
		&& previous->m_spawn_time == record->m_spawn_time;
	const float away = GetAwayAngle(record);

	std::array<float, RESOLVER_CANDIDATE_COUNT> yaws{};
	std::array<bool, RESOLVER_CANDIDATE_COUNT> valid{};

	auto set_candidate = [&](int id, float yaw) {
		if (id < 0 || id >= RESOLVER_CANDIDATE_COUNT || !std::isfinite(yaw))
			return;
		yaws[id] = math::NormalizedAngle(yaw);
		valid[id] = true;
	};

	// Core candidates retain one stable meaning in every resolver mode.
	set_candidate(RESOLVER_CANDIDATE_CURRENT_LBY, record->m_network_body);
	set_candidate(RESOLVER_CANDIDATE_CURRENT_EYE, record->m_network_eye_angles.y);
	set_candidate(RESOLVER_CANDIDATE_AWAY, away);
	set_candidate(RESOLVER_CANDIDATE_AWAY_OPPOSITE, away + 180.f);
	set_candidate(RESOLVER_CANDIDATE_AWAY_LEFT_110, away + 110.f);
	set_candidate(RESOLVER_CANDIDATE_AWAY_RIGHT_110, away - 110.f);
	if (previous_valid) {
		set_candidate(RESOLVER_CANDIDATE_PREVIOUS_LBY, previous->m_network_body);
		set_candidate(RESOLVER_CANDIDATE_PREVIOUS_EYE, previous->m_network_eye_angles.y);
	}

	// Server-reported and client-animstate foot yaw are separate candidates with separate
	// learned hit rates. Both may be available at once: when they agree they merge into one
	// cluster and reinforce confidence; when they disagree they compete on evidence.
	if (record->m_has_spotted_foot_yaw)
		set_candidate(RESOLVER_CANDIDATE_SPOTTED_FOOTYAW, record->m_spotted_foot_yaw);
	if (record->m_has_client_anim_foot_yaw)
		set_candidate(RESOLVER_CANDIDATE_CLIENT_ANIMSTATE, record->m_client_anim_foot_yaw);

	// Air candidates have fixed IDs; they never reuse standing candidate indices.
	if (record->m_mode == Modes::RESOLVE_AIR && record->m_velocity.length_2d() >= 60.f) {
		const float velocity_yaw = math::rad_to_deg(
			std::atan2(record->m_velocity.y, record->m_velocity.x));
		set_candidate(RESOLVER_CANDIDATE_AIR_OPPOSITE, velocity_yaw + 180.f);
		set_candidate(RESOLVER_CANDIDATE_AIR_LEFT_90, velocity_yaw - 90.f);
		set_candidate(RESOLVER_CANDIDATE_AIR_RIGHT_90, velocity_yaw + 90.f);
	}

	// Keep last-moving candidates separate from current-LBY candidates.
	const bool moving_record_valid = data->m_walk_record.m_sim_time > 0.f
		&& data->m_walk_record.m_player == data->m_player
		&& data->m_walk_record.m_spawn_time == record->m_spawn_time
		&& (data->m_walk_record.m_origin - record->m_origin).length() <= 128.f;
	if (moving_record_valid) {
		set_candidate(RESOLVER_CANDIDATE_LAST_MOVING_LBY, data->m_walk_record.m_network_body);
		set_candidate(RESOLVER_CANDIDATE_LAST_MOVING_LBY_OPPOSITE,
			data->m_walk_record.m_network_body + 180.f);
	}

	// A large eye-yaw change over a short simulation interval with stable LBY is
	// a rapid-yaw signature. Do not double-reward the legacy WALK/LBY guess here.
	const float tick_interval = g_csgo.m_globals ? g_csgo.m_globals->m_interval : 0.f;
	const float eye_yaw_rate = record->m_has_angle_history && tick_interval > 0.f
		&& record->m_sim_tick_delta > 0
		? std::fabs(record->m_eye_yaw_delta) /
			((float)record->m_sim_tick_delta * tick_interval)
		: 0.f;
	const bool rapid_eye_yaw = record->m_has_angle_history
		&& record->m_sim_tick_delta > 0 && record->m_sim_tick_delta <= 16
		&& std::fabs(record->m_eye_yaw_delta) >= 45.f
		&& std::fabs(record->m_lby_delta) < 15.f
		&& eye_yaw_rate >= 180.f;

	unsigned int total_attempts = 0;
	for (const auto& stats : data->m_candidate_stats)
		total_attempts += stats.m_hits + stats.m_misses + stats.m_ambiguous;

	resolver_score::Input<RESOLVER_CANDIDATE_COUNT> input;
	input.total_attempts = total_attempts;
	input.rotation = data->m_shots % RESOLVER_CANDIDATE_COUNT;
	for (int candidate = 0; candidate < RESOLVER_CANDIDATE_COUNT; ++candidate) {
		const ResolverCandidateStats& stats = data->m_candidate_stats[candidate];
		input.valid[candidate] = valid[candidate];
		input.yaw[candidate] = yaws[candidate];
		input.stats[candidate] = { stats.m_hits, stats.m_misses, stats.m_ambiguous };
	}

	// Each foot-yaw source is weighted by how well it has actually done against this enemy:
	// one that keeps missing loses influence automatically, one that works earns a bounded
	// boost. Server and client sources have separate candidate ids, so they learn separately.
	const float spotted_reliability = resolver_score::SourceReliability(
		input.stats[RESOLVER_CANDIDATE_SPOTTED_FOOTYAW]);
	const float client_reliability = resolver_score::SourceReliability(
		input.stats[RESOLVER_CANDIDATE_CLIENT_ANIMSTATE]);

	for (int candidate = 0; candidate < RESOLVER_CANDIDATE_COUNT; ++candidate) {
		if (!valid[candidate])
			continue;

		float evidence = 0.f;

		if (record->m_has_angle_history && record->m_sim_tick_delta > 0
			&& record->m_sim_tick_delta <= 16) {
			if (candidate == RESOLVER_CANDIDATE_CURRENT_LBY
				&& std::fabs(record->m_lby_delta) >= 35.f)
				evidence += 0.75f;
			if (candidate == RESOLVER_CANDIDATE_CURRENT_EYE
				&& std::fabs(record->m_eye_yaw_delta) <= 15.f)
				evidence += 0.20f;
			if (candidate == RESOLVER_CANDIDATE_PREVIOUS_EYE
				&& std::fabs(record->m_eye_yaw_delta) >= 45.f
				&& std::fabs(record->m_lby_delta) < 15.f)
				evidence += rapid_eye_yaw ? 0.45f : 0.25f;
			if (candidate == RESOLVER_CANDIDATE_PREVIOUS_LBY
				&& std::fabs(record->m_lby_delta) < 15.f)
				evidence += 0.10f;
		}

		// The independent spotted observation is the primary prior, weighted by recency,
		// history consistency, and how reliable it has proven against this enemy.
		if (candidate == RESOLVER_CANDIDATE_SPOTTED_FOOTYAW)
			evidence += 1.50f * record->m_spotted_foot_yaw_confidence * spotted_reliability;

		// Local animstate is intentionally weaker: scaled by its own continuity confidence
		// and by its own learned reliability. It is never labelled as server data.
		if (candidate == RESOLVER_CANDIDATE_CLIENT_ANIMSTATE)
			evidence += 0.30f * record->m_client_anim_foot_yaw_confidence * client_reliability;

		// Preserve each legacy mode's baseline as an explicit prior.
		if (candidate == RESOLVER_CANDIDATE_CURRENT_LBY && !rapid_eye_yaw
			&& (record->m_mode == Modes::RESOLVE_WALK || record->m_mode == Modes::RESOLVE_BODY))
			evidence += 0.35f;
		if (candidate == RESOLVER_CANDIDATE_LAST_MOVING_LBY
			&& (record->m_mode == Modes::RESOLVE_STOPPED_MOVING
				|| record->m_mode == Modes::RESOLVE_STAND1))
			evidence += 0.35f;
		if (record->m_mode == Modes::RESOLVE_AIR) {
			const int legacy_air = RESOLVER_CANDIDATE_AIR_OPPOSITE + (data->m_shots % 3);
			if (candidate == legacy_air)
				evidence += 0.35f;
		}
		// In the legacy STAND2 sequence, the first angle is away + 180.
		// Rewarding a candidate merely for matching that same fallback feeds the
		// legacy choice back into the adaptive score and pins away_opposite.
		if (!rapid_eye_yaw && candidate != RESOLVER_CANDIDATE_AWAY_OPPOSITE
			&& std::fabs(math::NormalizedAngle(yaws[candidate] - legacy_yaw)) <= 3.f)
			evidence += 0.18f;

		input.evidence[candidate] = evidence;
	}

	// Cluster near-identical candidates, pick the winning cluster, and compute a normalized
	// confidence. Pure logic, unit-tested in tests/resolver_scoring_test.cpp.
	const resolver_score::Result<RESOLVER_CANDIDATE_COUNT> result = resolver_score::Evaluate(input);
	if (result.best < 0)
		return;

	const int best_candidate = result.best;
	const auto& scores = result.score_by_candidate;

	const bool server_in_cluster =
		((result.cluster_mask >> RESOLVER_CANDIDATE_SPOTTED_FOOTYAW) & 1u) != 0;
	const bool client_in_cluster =
		((result.cluster_mask >> RESOLVER_CANDIDATE_CLIENT_ANIMSTATE) & 1u) != 0;
	const char* foot_src = server_in_cluster
		? (client_in_cluster ? "SPOT_SERVER+FOOT_CLIENT_ANIM" : "SPOT_SERVER")
		: (client_in_cluster ? "FOOT_CLIENT_ANIM" : "FOOT_NONE");

	record->m_resolver_candidate = best_candidate;
	record->m_resolver_source = best_candidate;
	record->m_eye_angles.y = result.yaw;
	record->m_resolver_confidence = result.confidence;
	record->m_resolver_cluster_mask = result.cluster_mask;
	record->m_resolver_foot_sources = (server_in_cluster ? 1 : 0) | (client_in_cluster ? 2 : 0);

	const ResolverCandidateStats& picked = data->m_candidate_stats[best_candidate];

	if (g_menu.main.aimbot.resolver_file_log.get()) {
		static const char* names[RESOLVER_CANDIDATE_COUNT] = {
			"current_lby", "previous_lby", "current_eye", "previous_eye",
			"away", "away_opposite", "away_left_110", "away_right_110",
			"spotted_server_footyaw", "client_animstate_fallback",
			"air_velocity_opposite", "air_velocity_left_90", "air_velocity_right_90",
			"last_moving_lby", "last_moving_lby_opposite"
		};
		std::ostringstream details;
		details << "CANDIDATES idx=" << (data->m_player ? data->m_player->index() : 0)
			<< " mode=" << (int)record->m_mode << " sim_tick=" << record->m_sim_tick
			<< " picked=" << best_candidate << " name=" << names[best_candidate]
			<< " spotted_age=" << record->m_spotted_foot_yaw_age
			<< " spotted_conf=" << record->m_spotted_foot_yaw_confidence
			<< " eye_yaw_rate=" << std::fixed << std::setprecision(1) << eye_yaw_rate
			<< " rapid_eye_yaw=" << (rapid_eye_yaw ? 1 : 0)
			<< " raw_flags=" << record->m_flags
			<< " resolver_flags=" << record->m_resolver_flags
			<< " foot_src=" << foot_src
			<< " clusters=" << result.cluster_count
			<< " cluster_size=" << result.cluster_size
			<< " cluster_mask=0x" << std::hex << result.cluster_mask << std::dec
			<< " confidence=" << std::setprecision(3) << record->m_resolver_confidence
			<< " client_conf=" << record->m_client_anim_foot_yaw_confidence;
		for (int candidate = 0; candidate < RESOLVER_CANDIDATE_COUNT; ++candidate) {
			const ResolverCandidateStats& stats = data->m_candidate_stats[candidate];
			details << " | c" << candidate << "=" << names[candidate]
				<< " valid=" << (valid[candidate] ? 1 : 0);
			if (valid[candidate])
				details << " yaw=" << std::fixed << std::setprecision(1) << yaws[candidate]
					<< " score=" << std::setprecision(3) << scores[candidate];
			details << " H/M/A=" << stats.m_hits << "/" << stats.m_misses
				<< "/" << stats.m_ambiguous;
		}
		resolver_debug::Log(details.str());
	}

	if (g_menu.main.aimbot.resolver_debug.get()) {
		g_cl.print(
			"resolver-adaptive idx=%d mode=%d candidate=%d yaw=%.2f confidence=%.2f "
			"hits=%u misses=%u ambiguous=%u spotted_age=%.2f spotted_conf=%.2f animstate_fallback=%d foot_src=%s cluster=%d\n",
			data->m_player ? data->m_player->index() : 0, (int)record->m_mode,
			best_candidate, record->m_eye_angles.y, record->m_resolver_confidence,
			picked.m_hits, picked.m_misses, picked.m_ambiguous,
			record->m_spotted_foot_yaw_age, record->m_spotted_foot_yaw_confidence,
			best_candidate == RESOLVER_CANDIDATE_CLIENT_ANIMSTATE ? 1 : 0,
			foot_src, result.cluster_size);
	}
}

void Resolver::ResolveWalk( AimPlayer* data, LagRecord* record ) {
	record->m_resolver_candidate = -1;

	// apply lby to eyeangles.
	record->m_eye_angles.y = record->m_body;

	// delay body update.
	data->m_body_update = record->m_anim_time + 0.22f;

	// reset stand and body index.
	data->m_stand_index  = 0;
	data->m_stand_index2 = 0;
	data->m_body_index   = 0;

	// copy the last record that this player was walking
	// we need it later on because it gives us crucial data.
	std::memcpy( &data->m_walk_record, record, sizeof( LagRecord ) );
}

void Resolver::ResolveStand( AimPlayer* data, LagRecord* record ) {
	record->m_resolver_candidate = -1;

	// for no-spread call a seperate resolver.
	if( g_menu.main.config.mode.get( ) == 1 ) {
		StandNS( data, record );
		return;
	}

	// get predicted away angle for the player.
	float away = GetAwayAngle( record );

	// pointer for easy access.
	LagRecord* move = &data->m_walk_record;

	// we have a valid moving record.
	if( move->m_sim_time > 0.f ) {
		vec3_t delta = move->m_origin - record->m_origin;

		// check if moving record is close.
		if( delta.length( ) <= 128.f ) {
			// indicate that we are using the moving lby.
			data->m_moved = true;
		}
	}

	// a valid moving context was found
	if( data->m_moved ) {
		float diff = math::NormalizedAngle( record->m_body - move->m_body );
		float delta = record->m_anim_time - move->m_anim_time;

		// it has not been time for this first update yet.
		if( delta < 0.22f ) {
			// set angles to current LBY.
			record->m_eye_angles.y = move->m_body;

			// set resolve mode.
			record->m_mode = Modes::RESOLVE_STOPPED_MOVING;

			// exit out of the resolver, thats it.
			return;
		}

		// LBY SHOULD HAVE UPDATED HERE.
		else if( record->m_anim_time >= data->m_body_update ) {
			// only shoot the LBY flick 3 times.
			// if we happen to miss then we most likely mispredicted.
			if( data->m_body_index <= 3 ) {
				// set angles to current LBY.
				record->m_eye_angles.y = record->m_body;

				// predict next body update.
				data->m_body_update = record->m_anim_time + 1.1f;

				// set the resolve mode.
				record->m_mode = Modes::RESOLVE_BODY;

				return;
			}

			// set to stand1 -> known last move.
			record->m_mode = Modes::RESOLVE_STAND1;

			C_AnimationLayer* curr = &record->m_layers[ 3 ];
			int act = data->m_player->GetSequenceActivity( curr->m_sequence );

			// ok, no fucking update. apply big resolver.
			record->m_eye_angles.y = move->m_body;

			// every third shot do some fuckery.
			if ( !( data->m_stand_index % 3 ) )
				record->m_eye_angles.y += g_csgo.RandomFloat( -35.f, 35.f );

			// jesus we can fucking stop missing can we?
			if( data->m_stand_index > 6 && act != 980 ) {
				// lets just hope they switched ang after move.
				record->m_eye_angles.y = move->m_body + 180.f;
			}

			// we missed 4 shots.
			else if( data->m_stand_index > 4 && act != 980 ) {
				// try backwards.
				record->m_eye_angles.y = away + 180.f;
			}

			return;
		}
	}

	// Keep the original stand sequence as the fallback / legacy baseline.
	record->m_mode = Modes::RESOLVE_STAND2;
	switch (data->m_stand_index2 % 6) {
	case 0: record->m_eye_angles.y = away + 180.f; break;
	case 1: record->m_eye_angles.y = record->m_body; break;
	case 2: record->m_eye_angles.y = record->m_body + 180.f; break;
	case 3: record->m_eye_angles.y = record->m_body + 110.f; break;
	case 4: record->m_eye_angles.y = record->m_body - 110.f; break;
	case 5: record->m_eye_angles.y = away; break;
	default: break;
	}
}

void Resolver::StandNS( AimPlayer* data, LagRecord* record ) {
	// get away angles.
	float away = GetAwayAngle( record );

	switch( data->m_shots % 8 ) {
	case 0:
		record->m_eye_angles.y = away + 180.f;
		break;

	case 1:
		record->m_eye_angles.y = away + 90.f;
		break;
	case 2:
		record->m_eye_angles.y = away - 90.f;
		break;

	case 3:
		record->m_eye_angles.y = away + 45.f;
		break;
	case 4:
		record->m_eye_angles.y = away - 45.f;
		break;

	case 5:
		record->m_eye_angles.y = away + 135.f;
		break;
	case 6:
		record->m_eye_angles.y = away - 135.f;
		break;

	case 7:
		record->m_eye_angles.y = away + 0.f;
		break;

	default:
		break;
	}

	// force LBY to not fuck any pose and do a true bruteforce.
	record->m_body = record->m_eye_angles.y;
}

void Resolver::ResolveAir( AimPlayer* data, LagRecord* record ) {
	record->m_resolver_candidate = -1;

	// for no-spread call a seperate resolver.
	if( g_menu.main.config.mode.get( ) == 1 ) {
		AirNS( data, record );
		return;
	}

	// else run our matchmaking air resolver.

	// we have barely any speed. 
	// either we jumped in place or we just left the ground.
	// or someone is trying to fool our resolver.
	if( record->m_velocity.length_2d( ) < 60.f ) {
		// set this for completion.
		// so the shot parsing wont pick the hits / misses up.
		// and process them wrongly.
		record->m_mode = Modes::RESOLVE_STAND;

		// invoke our stand resolver.
		ResolveStand( data, record );

		// we are done.
		return;
	}

	// try to predict the direction of the player based on his velocity direction.
	// this should be a rough estimation of where he is looking.
	float velyaw = math::rad_to_deg( std::atan2( record->m_velocity.y, record->m_velocity.x ) );

	switch( data->m_shots % 3 ) {
	case 0:
		record->m_eye_angles.y = velyaw + 180.f;
		break;

	case 1:
		record->m_eye_angles.y = velyaw - 90.f;
		break;

	case 2:
		record->m_eye_angles.y = velyaw + 90.f;
		break;
	}
}

void Resolver::AirNS( AimPlayer* data, LagRecord* record ) {
	// get away angles.
	float away = GetAwayAngle( record );

	switch( data->m_shots % 9 ) {
	case 0:
		record->m_eye_angles.y = away + 180.f;
		break;

	case 1:
		record->m_eye_angles.y = away + 150.f;
		break;
	case 2:
		record->m_eye_angles.y = away - 150.f;
		break;

	case 3:
		record->m_eye_angles.y = away + 165.f;
		break;
	case 4:
		record->m_eye_angles.y = away - 165.f;
		break;

	case 5:
		record->m_eye_angles.y = away + 135.f;
		break;
	case 6:
		record->m_eye_angles.y = away - 135.f;
		break;

	case 7:
		record->m_eye_angles.y = away + 90.f;
		break;
	case 8:
		record->m_eye_angles.y = away - 90.f;
		break;

	default:
		break;
	}
}

void Resolver::ResolvePoses( Player* player, LagRecord* record ) {
	AimPlayer* data = &g_aimbot.m_players[ player->index( ) - 1 ];

	// only do this bs when in air.
	if( record->m_mode == Modes::RESOLVE_AIR ) {
		// ang = pose min + pose val x ( pose range )

		// lean_yaw
		player->m_flPoseParameter( )[ 2 ]  = g_csgo.RandomInt( 0, 4 ) * 0.25f;   

		// body_yaw
		player->m_flPoseParameter( )[ 11 ] = g_csgo.RandomInt( 1, 3 ) * 0.25f;
	}
}
