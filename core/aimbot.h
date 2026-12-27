#pragma once

enum HitscanMode : int {
	NORMAL  = 0,
	LETHAL  = 1,
	LETHAL2 = 3,
	PREFER  = 4
};

struct AnimationBackup_t {
	vec3_t               m_origin, m_abs_origin;
	vec3_t               m_velocity, m_abs_velocity;
	int                  m_flags, m_eflags;
	float                m_duck, m_body;
	ang_t                m_eye_angles, m_abs_angles, m_abs_rotation;
	ang_t                m_rotation, m_network_angles;
	bool                 m_client_side_animation;
	CCSGOPlayerAnimState m_anim_state;
	C_AnimationLayer     m_layers[ 13 ];
	float                m_poses[ 24 ];
};

struct HitscanData_t {
	float  m_damage;
	vec3_t m_pos;

	__forceinline HitscanData_t( ) : m_damage{ 0.f }, m_pos{} {}
};

struct HitscanBox_t {
	int         m_index;
	HitscanMode m_mode;

	__forceinline bool operator==( const HitscanBox_t& c ) const {
		return m_index == c.m_index && m_mode == c.m_mode;
	}
};

// Candidate IDs are stable across modes and persisted in LagRecord / ShotRecord.
enum ResolverCandidateId : int {
	RESOLVER_CANDIDATE_CURRENT_LBY = 0,
	RESOLVER_CANDIDATE_PREVIOUS_LBY,
	RESOLVER_CANDIDATE_CURRENT_EYE,
	RESOLVER_CANDIDATE_PREVIOUS_EYE,
	RESOLVER_CANDIDATE_AWAY,
	RESOLVER_CANDIDATE_AWAY_OPPOSITE,
	RESOLVER_CANDIDATE_AWAY_LEFT_110,
	RESOLVER_CANDIDATE_AWAY_RIGHT_110,
	RESOLVER_CANDIDATE_SPOTTED_FOOTYAW,
	RESOLVER_CANDIDATE_CLIENT_ANIMSTATE,
	RESOLVER_CANDIDATE_AIR_OPPOSITE,
	RESOLVER_CANDIDATE_AIR_LEFT_90,
	RESOLVER_CANDIDATE_AIR_RIGHT_90,
	RESOLVER_CANDIDATE_LAST_MOVING_LBY,
	RESOLVER_CANDIDATE_LAST_MOVING_LBY_OPPOSITE
};

constexpr int RESOLVER_CANDIDATE_COUNT = 15;
constexpr float RESOLVER_SPOTTED_FOOTYAW_MAX_AGE = 1.5f;
constexpr float RESOLVER_SPOTTED_FOOTYAW_MAX_ORIGIN_DELTA = 512.f;
constexpr size_t RESOLVER_SPOTTED_HISTORY_SIZE = 128;

struct SpottedFootYawSample {
	Player*        m_player = nullptr;
	float          m_spawn_time = 0.f;
	float          m_receive_time = 0.f;
	int            m_client_tick = 0;
	int            m_server_tick = 0;
	float          m_yaw = 0.f;
	vec3_t         m_origin{};
	std::uint64_t  m_generation = 0;
	bool           m_valid = false;
};

struct ResolverCandidateStats {
	unsigned int m_hits = 0;
	unsigned int m_misses = 0;
	// Ambiguous impact rays are counted for exploration, not as confirmed resolver misses.
	unsigned int m_ambiguous = 0;
};

class AimPlayer {
public:
	using records_t   = std::deque< std::shared_ptr< LagRecord > >;
	using hitboxcan_t = stdpp::unique_vector< HitscanBox_t >;

public:
	// essential data.
	Player*   m_player;
	float	  m_spawn;
	records_t m_records;

	// aimbot data.
	hitboxcan_t m_hitboxes;
	
	// resolve data.
	int       m_shots;
	int       m_missed_shots;
	LagRecord m_walk_record;

	float     m_body_update;
	bool      m_moved;

	int m_stand_index;
	int m_stand_index2;
	int m_body_index;

	// Current radar snapshot; new_update clears only this view, never the history ring.
	float  m_spotted_foot_yaw = 0.f;
	float  m_spotted_foot_yaw_time = 0.f;
	int    m_spotted_foot_yaw_tick = 0;
	int    m_spotted_foot_yaw_server_tick = 0;
	vec3_t m_spotted_foot_yaw_origin{};
	bool   m_has_spotted_foot_yaw = false;
	std::uint64_t m_spotted_snapshot_generation = 0;

	// Persistent per-slot history also receives observations while the entity is dormant.
	std::array< SpottedFootYawSample, RESOLVER_SPOTTED_HISTORY_SIZE > m_spotted_history{};
	std::size_t m_spotted_history_head = 0;
	std::size_t m_spotted_history_count = 0;
	Player* m_spotted_owner = nullptr;
	float m_spotted_owner_spawn = 0.f;

	void ClearSpottedFootYawSnapshot(std::uint64_t generation = 0);
	void ClearSpottedFootYawHistory();
	void ClearSpottedFootYaw();
	void ValidateSpottedOwner(Player* player);
	void AddSpottedFootYaw(Player* player, float yaw, const vec3_t& origin,
		float receive_time, int client_tick, int server_tick, std::uint64_t generation);
	bool GetLatestSpottedFootYaw(Player* player, float spawn_time, const vec3_t& origin,
		float now, float& yaw, float& age, float& confidence, int& client_tick,
		int& server_tick, std::uint64_t& generation) const;

	// Outcome feedback is isolated per enemy and per candidate.
	std::array< ResolverCandidateStats, RESOLVER_CANDIDATE_COUNT > m_candidate_stats{};

	// Outcomes are credited to the chosen candidate and to every candidate in its cluster
	// (those that pointed at the same yaw), so agreeing sources learn together instead of
	// splitting the same evidence. 'cluster_mask' is the per-shot snapshot taken at fire time.
	template <typename Fn>
	__forceinline void ForEachCreditedCandidate(int candidate, std::uint32_t cluster_mask, Fn&& fn) {
		if (candidate < 0 || candidate >= RESOLVER_CANDIDATE_COUNT)
			return;

		fn(candidate);
		for (int other = 0; other < RESOLVER_CANDIDATE_COUNT; ++other) {
			if (other != candidate && (cluster_mask & (1u << other)))
				fn(other);
		}
	}

	__forceinline void RecordResolverHit(int candidate, std::uint32_t cluster_mask = 0) {
		ForEachCreditedCandidate(candidate, cluster_mask, [&](int id) { ++m_candidate_stats[id].m_hits; });
	}

	__forceinline void RecordResolverMiss(int candidate, std::uint32_t cluster_mask = 0) {
		ForEachCreditedCandidate(candidate, cluster_mask, [&](int id) { ++m_candidate_stats[id].m_misses; });
	}

	__forceinline void RecordResolverAmbiguous(int candidate, std::uint32_t cluster_mask = 0) {
		ForEachCreditedCandidate(candidate, cluster_mask, [&](int id) { ++m_candidate_stats[id].m_ambiguous; });
	}

	__forceinline void UndoResolverMiss(int candidate, std::uint32_t cluster_mask = 0) {
		ForEachCreditedCandidate(candidate, cluster_mask, [&](int id) {
			if (m_candidate_stats[id].m_misses > 0)
				--m_candidate_stats[id].m_misses;
		});
	}

	__forceinline void UndoResolverAmbiguous(int candidate, std::uint32_t cluster_mask = 0) {
		ForEachCreditedCandidate(candidate, cluster_mask, [&](int id) {
			if (m_candidate_stats[id].m_ambiguous > 0)
				--m_candidate_stats[id].m_ambiguous;
		});
	}

	__forceinline void ResetResolverStats() {
		for (auto& stat : m_candidate_stats)
			stat = {};
	}

	// data about the LBY proxy.
	float m_body;
	float m_old_body;

	//std::deque< float >            m_lbyt_update;
	//std::deque< float >			   m_prefer_stand;
	//std::deque< float >            m_prefer_air;

public:
	void UpdateAnimations( LagRecord* record );
	void OnNetUpdate( Player* player );
	void OnRoundStart( Player* player );
	void SetupHitboxes( LagRecord* record, bool history );
	bool SetupHitboxPoints( LagRecord* record, BoneArray* bones, int index, std::vector< vec3_t >& points );
	bool GetBestAimPosition( vec3_t& aim, float& damage, LagRecord* record );

public:
	void reset( ) {
		m_player       = nullptr;
		m_spawn        = 0.f;
		m_walk_record  = LagRecord{};
		m_shots        = 0;
		m_missed_shots = 0;
		m_stand_index = 0;
		m_stand_index2 = 0;
		m_body_index = 0;
		m_body_update = 0.f;
		m_moved = false;
		m_body = 0.f;
		m_old_body = 0.f;
		ClearSpottedFootYaw();
		ResetResolverStats();

		m_records.clear( );
		m_hitboxes.clear( );
	}
};

class Aimbot {
private:
	struct target_t {
		Player*    m_player;
		AimPlayer* m_data;
	};

	struct knife_target_t {
		target_t  m_target;
		LagRecord m_record;
	};

	struct table_t {
		uint8_t swing[ 2 ][ 2 ][ 2 ]; // [ first ][ armor ][ back ]
		uint8_t stab[ 2 ][ 2 ];		  // [ armor ][ back ]
	};

	const table_t m_knife_dmg{ { { { 25, 90 }, { 21, 76 } }, { { 40, 90 }, { 34, 76 } } }, { { 65, 180 }, { 55, 153 } } };

	std::array< ang_t, 12 > m_knife_ang{
		ang_t{ 0.f, 0.f, 0.f }, ang_t{ 0.f, -90.f, 0.f }, ang_t{ 0.f, 90.f, 0.f }, ang_t{ 0.f, 180.f, 0.f },
		ang_t{ -80.f, 0.f, 0.f }, ang_t{ -80.f, -90.f, 0.f }, ang_t{ -80.f, 90.f, 0.f }, ang_t{ -80.f, 180.f, 0.f },
		ang_t{ 80.f, 0.f, 0.f }, ang_t{ 80.f, -90.f, 0.f }, ang_t{ 80.f, 90.f, 0.f }, ang_t{ 80.f, 180.f, 0.f }
	};

public:
	std::array< AimPlayer, 64 > m_players;
	std::vector< AimPlayer* >   m_targets;

	BackupRecord m_backup[ 64 ];

	// target selection stuff.
	float m_best_dist;
	float m_best_fov;
	float m_best_damage;
	int   m_best_hp;
	float m_best_lag;
	float m_best_height;
	
	// found target stuff.
	Player*    m_target;
	ang_t      m_angle;
	vec3_t     m_aim;
	float      m_damage;
	LagRecord* m_record;

	// fake latency stuff.
	bool       m_fake_latency;

	bool m_stop;

public:
	__forceinline void reset( ) {
		// reset aimbot data.
		init( );

		// reset all players data.
		for( auto& p : m_players )
			p.reset( );
	}

	__forceinline bool IsValidTarget( Player* player ) {
		if( !player )
			return false;

		if( !player->IsPlayer( ) )
			return false;

		if( !player->alive( ) )
			return false;

		if( player->m_bIsLocalPlayer( ) )
			return false;

		if( !player->enemy( g_cl.m_local ) )
			return false;

		return true;
	}

public:
	// aimbot.
	void init( );
	void StripAttack( );
	void think( );
	void find( );
	bool CheckHitchance( Player* player, const ang_t& angle );
	bool SelectTarget( LagRecord* record, const vec3_t& aim, float damage );
	void apply( );
	void NoSpread( );

	// knifebot.
	void knife( );
	bool CanKnife( LagRecord* record, ang_t angle, bool& stab );
	bool KnifeTrace( vec3_t dir, bool stab, CGameTrace* trace );
	bool KnifeIsBehind( LagRecord* record );
};

extern Aimbot g_aimbot;