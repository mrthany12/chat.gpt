#include "includes.h"
#include <cstring>

namespace {
	std::uint64_t g_spotted_snapshot_generation = 0;

	struct ProtoReader {
		const uint8_t* m_current;
		const uint8_t* m_end;

		bool ReadVarint(uint64_t& value) {
			value = 0;
			for (int shift = 0; shift < 70 && m_current < m_end; shift += 7) {
				const uint8_t byte = *m_current++;
				if (shift == 63 && (byte & 0xfe))
					return false;
				value |= (uint64_t)(byte & 0x7f) << shift;
				if (!(byte & 0x80))
					return true;
			}
			return false;
		}

		bool ReadLength(const uint8_t*& data, size_t& length) {
			uint64_t size = 0;
			if (!ReadVarint(size) || size > (uint64_t)(m_end - m_current))
				return false;
			data = m_current;
			length = (size_t)size;
			m_current += length;
			return true;
		}

		bool Skip(unsigned int wire) {
			uint64_t value = 0;
			switch (wire) {
			case 0:
				return ReadVarint(value);
			case 1:
				if (m_end - m_current < 8) return false;
				m_current += 8;
				return true;
			case 2: {
				const uint8_t* data = nullptr;
				size_t length = 0;
				return ReadLength(data, length);
			}
			case 5:
				if (m_end - m_current < 4) return false;
				m_current += 4;
				return true;
			default:
				return false;
			}
		}
	};

	bool ParseSpottedEntity(const uint8_t* data, size_t size,
		int& entity_index, int& class_id, int& angle_y,
		int& origin_x, int& origin_y, int& origin_z) {
		ProtoReader reader{ data, data + size };
		bool has_index = false, has_class = false, has_yaw = false;
		while (reader.m_current < reader.m_end) {
			uint64_t key = 0, value = 0;
			if (!reader.ReadVarint(key) || key == 0)
				return false;
			const unsigned int field = (unsigned int)(key >> 3);
			const unsigned int wire = (unsigned int)(key & 7);
			if (wire == 0 && (field == 1 || field == 2 || field == 3 ||
				field == 4 || field == 5 || field == 6)) {
				if (!reader.ReadVarint(value))
					return false;
				switch (field) {
				case 1: entity_index = (int)(int32_t)value; has_index = true; break;
				case 2: class_id = (int)(int32_t)value; has_class = true; break;
				case 3: origin_x = (int)(int32_t)value; break;
				case 4: origin_y = (int)(int32_t)value; break;
				case 5: origin_z = (int)(int32_t)value; break;
				case 6: angle_y = (int)(int32_t)value; has_yaw = true; break;
				}
			}
			else if (!reader.Skip(wire))
				return false;
		}
		return has_index && has_class && has_yaw;
	}

	bool IsPlayerClassId(int class_id) {
		for (ClientClass* current = g_csgo.m_client ? g_csgo.m_client->GetAllClasses() : nullptr;
			current; current = current->m_pNext) {
			if (current->m_pNetworkName && std::strcmp(current->m_pNetworkName, "CCSPlayer") == 0)
				return current->m_ClassID == class_id;
		}
		return false;
	}

	void ClearSpottedFootYawSnapshot() {
		++g_spotted_snapshot_generation;
		for (auto& player : g_aimbot.m_players)
			player.ClearSpottedFootYawSnapshot(g_spotted_snapshot_generation);
	}

	void ProcessSpottedFootYawMessage(const void* message, int size) {
		if (!message || size <= 0 || !g_csgo.m_globals || !g_csgo.m_client)
			return;

		ProtoReader reader{
			static_cast<const uint8_t*>(message),
			static_cast<const uint8_t*>(message) + size
		};

		while (reader.m_current < reader.m_end) {
			uint64_t key = 0, value = 0;
			if (!reader.ReadVarint(key) || key == 0)
				return;

			const unsigned int field = (unsigned int)(key >> 3);
			const unsigned int wire = (unsigned int)(key & 7);
			if (field == 1 && wire == 0) {
				if (!reader.ReadVarint(value))
					return;
				if (value != 0)
					ClearSpottedFootYawSnapshot();
			}
			else if (field == 2 && wire == 2) {
				const uint8_t* nested = nullptr;
				size_t nested_size = 0;
				if (!reader.ReadLength(nested, nested_size))
					return;

				int index = -1, class_id = -1, yaw = 0;
				int x = 0, y = 0, z = 0;
				if (!ParseSpottedEntity(nested, nested_size, index, class_id, yaw, x, y, z))
					continue;

				if (index < 1 || index > g_csgo.m_globals->m_max_clients ||
					index > (int)g_aimbot.m_players.size() || !IsPlayerClassId(class_id))
					continue;

				Player* player = g_csgo.m_entlist->GetClientEntity< Player* >(index);
				if (!player)
					continue;

				AimPlayer& data = g_aimbot.m_players[index - 1];
				const vec3_t spotted_origin((float)(x * 4), (float)(y * 4), (float)(z * 4));
				const int server_tick = g_csgo.m_cl ? g_csgo.m_cl->m_server_tick : 0;
				data.AddSpottedFootYaw(player, (float)yaw, spotted_origin,
					g_csgo.m_globals->m_curtime, g_csgo.m_globals->m_tick_count,
					server_tick, g_spotted_snapshot_generation);

				if (g_menu.main.aimbot.resolver_file_log.get()) {
					resolver_debug::Log(tfm::format(
						"SPOTTED_FOOTYAW idx=%d yaw=%.2f origin=(%.1f,%.1f,%.1f) client_tick=%d server_tick=%d generation=%llu ring_count=%zu",
						index, data.m_spotted_foot_yaw,
						data.m_spotted_foot_yaw_origin.x,
						data.m_spotted_foot_yaw_origin.y,
						data.m_spotted_foot_yaw_origin.z,
						data.m_spotted_foot_yaw_tick,
						data.m_spotted_foot_yaw_server_tick,
						(unsigned long long)data.m_spotted_snapshot_generation,
						data.m_spotted_history_count));
				}
			}
			else if (!reader.Skip(wire))
				return;
		}
	}
}

bool Hooks::DispatchUserMessage(int msg_type, int32_t flags, int size, const void* msg) {
	// CS_UM_ProcessSpottedEntityUpdate = 25. Parse the protobuf payload without modifying it.
	if (msg_type == 25)
		ProcessSpottedFootYawMessage(msg, size);

	return g_hooks.m_DispatchUserMessage
		? g_hooks.m_DispatchUserMessage(this, msg_type, flags, size, msg)
		: false;
}


void Hooks::LevelInitPreEntity( const char* map ) {
	float rate{ 1.f / g_csgo.m_globals->m_interval };

	// set rates when joining a server.
	g_csgo.cl_updaterate->SetValue( rate );
	g_csgo.cl_cmdrate->SetValue( rate );

	g_aimbot.reset( );
	g_visuals.m_hit_start = g_visuals.m_hit_end = g_visuals.m_hit_duration = 0.f;

	// invoke original method.
	g_hooks.m_client.GetOldMethod< LevelInitPreEntity_t >( CHLClient::LEVELINITPREENTITY )( this, map );
}

void Hooks::LevelInitPostEntity( ) {
	g_cl.OnMapload( );

	// invoke original method.
	g_hooks.m_client.GetOldMethod< LevelInitPostEntity_t >( CHLClient::LEVELINITPOSTENTITY )( this );
}

void Hooks::LevelShutdown( ) {
	g_aimbot.reset( );

	g_cl.m_local       = nullptr;
	g_cl.m_weapon      = nullptr;
	g_cl.m_processing  = false;
	g_cl.m_weapon_info = nullptr;
	g_cl.m_round_end   = false;

	g_cl.m_sequences.clear( );

	// invoke original method.
	g_hooks.m_client.GetOldMethod< LevelShutdown_t >( CHLClient::LEVELSHUTDOWN )( this );
}

/*int Hooks::IN_KeyEvent( int evt, int key, const char* bind ) {
	// see if this key event was fired for the drop bind.
	/*if( bind && FNV1a::get( bind ) == HASH( "drop" ) ) {
		// down.
		if( evt ) {
			g_cl.m_drop = true;
			g_cl.m_drop_query = 2;
			g_cl.print( "drop\n" );
		}

		// up.
		else 
			g_cl.m_drop = false;

		// ignore the event.
		return 0;
	}

	return g_hooks.m_client.GetOldMethod< IN_KeyEvent_t >( CHLClient::INKEYEVENT )( this, evt, key, bind );
}*/

void Hooks::FrameStageNotify( Stage_t stage ) {
	// save stage.
	if( stage != FRAME_START )
		g_cl.m_stage = stage;

	// damn son.
	g_cl.m_local = g_csgo.m_entlist->GetClientEntity< Player* >( g_csgo.m_engine->GetLocalPlayer( ) );

	if( stage == FRAME_RENDER_START ) {	
		// apply local player animated angles.
		g_cl.SetAngles( );

		// apply local player animation fix.
		g_cl.UpdateAnimations( );

        // draw our custom beams.
        g_visuals.DrawBeams( );
	}

	// call og.
	g_hooks.m_client.GetOldMethod< FrameStageNotify_t >( CHLClient::FRAMESTAGENOTIFY )( this, stage );

	if( stage == FRAME_RENDER_START ) {
		// ...
	}

	else if( stage == FRAME_NET_UPDATE_POSTDATAUPDATE_START ) {
		// restore non-compressed netvars.
		// g_netdata.apply( );

		g_skins.think( );
	}

	else if( stage == FRAME_NET_UPDATE_POSTDATAUPDATE_END ) {
		g_visuals.NoSmoke( );
	}

	else if( stage == FRAME_NET_UPDATE_END ) {
        // restore non-compressed netvars.
		g_netdata.apply( );

		// update all players.
		for( int i{ 1 }; i <= g_csgo.m_globals->m_max_clients; ++i ) {
			Player* player = g_csgo.m_entlist->GetClientEntity< Player* >( i );
			if( !player || player->m_bIsLocalPlayer( ) )
				continue;

			AimPlayer* data = &g_aimbot.m_players[ i - 1 ];
			data->OnNetUpdate( player );
		}
	}
}