#pragma once

// Pure candidate-scoring logic for the adaptive resolver.
//
// This header deliberately has no engine dependencies so it can be compiled and
// unit-tested outside the game (see tests/resolver_scoring_test.cpp).
//
// Model:
//   * Every candidate has a yaw, a prior "evidence" weight supplied by the caller
//     (already scaled by source freshness / reliability), and per-enemy hit/miss stats.
//   * Candidates that point at nearly the same yaw are merged into a cluster. The
//     cluster is scored by its best member plus a bounded bonus for members that
//     independently agree, so agreement raises confidence instead of splitting
//     exploration shots between near-identical angles.
//   * Confidence is a softmax share over cluster *exploit* scores (no exploration
//     bonus), scaled by the learned hit rate of the winning member. Exploring a weak
//     cluster therefore reports low confidence rather than pretending to be sure.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace resolver_score {

struct Stats {
	unsigned int hits      = 0;
	unsigned int misses    = 0;
	// Ambiguous impact rays count toward exploration only, never as confirmed misses.
	unsigned int ambiguous = 0;
};

inline float WrapDegrees(float angle) {
	if (!std::isfinite(angle))
		return 0.f;

	angle = std::fmod(angle, 360.f);
	if (angle > 180.f)
		angle -= 360.f;
	else if (angle < -180.f)
		angle += 360.f;

	return angle;
}

inline float AngleDistance(float a, float b) {
	return std::fabs(WrapDegrees(a - b));
}

// Beta(1,1) posterior mean: 0.5 with no data, converging to the observed rate.
inline float PosteriorHitRate(const Stats& stats) {
	const unsigned int confirmed = stats.hits + stats.misses;
	return (float)(stats.hits + 1) / (float)(confirmed + 2);
}

// Multiplier applied to a data source's evidence (server spotted yaw, client animstate).
// 1.0 at the uninformed prior, so a new enemy gets the nominal weight. A source that keeps
// missing against this enemy falls toward the 0.1 floor and stops steering selection;
// one that keeps hitting is allowed a modest boost, capped so it cannot lock in.
inline float SourceReliability(const Stats& stats) {
	return std::clamp(2.f * PosteriorHitRate(stats), 0.1f, 1.5f);
}

template <std::size_t N>
struct Input {
	static_assert(N > 0 && N <= 32, "candidate ids must fit a 32-bit cluster mask");

	std::array<bool, N>  valid{};
	std::array<float, N> yaw{};
	// Non-negative prior weight per candidate. Unavailable candidates are excluded via
	// 'valid', never by assigning a huge negative score.
	std::array<float, N> evidence{};
	std::array<Stats, N> stats{};

	unsigned int total_attempts = 0;
	int          rotation       = 0;     // rotates the tie-break so equal scores don't pin one id.
	float        cluster_deg    = 6.f;   // candidates within this angle of an anchor merge.
	float        explore_scale  = 0.35f;
	float        softmax_temp   = 0.30f;
};

template <std::size_t N>
struct Result {
	int           best          = -1;   // representative candidate id (cluster anchor).
	float         yaw           = 0.f;
	float         confidence    = 0.f;  // normalized, 0..1.
	float         score         = std::numeric_limits<float>::lowest();
	std::uint32_t cluster_mask  = 0;    // every candidate id that agreed with the chosen yaw.
	int           cluster_size  = 0;
	int           cluster_count = 0;

	std::array<float, N> score_by_candidate{}; // lowest() for unavailable candidates.
	std::array<int, N>   cluster_of{};         // -1 for unavailable candidates.
};

template <std::size_t N>
Result<N> Evaluate(const Input<N>& in) {
	Result<N> out;
	out.score_by_candidate.fill(std::numeric_limits<float>::lowest());
	out.cluster_of.fill(-1);

	std::array<float, N> hit_rate{}, individual{}, exploit{};
	std::array<int, N>   order{};
	std::size_t          count = 0;

	const float log_total = std::log((float)in.total_attempts + 2.f);
	const int   n         = (int)N;

	// Exploration costs real shots. Once some candidate has proven itself (at least two
	// confirmed outcomes and a hit rate well above the prior), scale exploration down so an
	// untried angle with no supporting evidence cannot displace it after a handful of
	// shots. With no proven leader the factor is 1.0, i.e. full exploration.
	float leader_rate = 0.5f;
	for (int i = 0; i < n; ++i) {
		if (!in.valid[i] || !std::isfinite(in.yaw[i]))
			continue;

		const Stats& stats = in.stats[i];
		if (stats.hits + stats.misses >= 2)
			leader_rate = (std::max)(leader_rate, PosteriorHitRate(stats));
	}
	const float explore_damping = std::clamp(1.5f - leader_rate, 0.35f, 1.0f);

	for (int i = 0; i < n; ++i) {
		if (!in.valid[i] || !std::isfinite(in.yaw[i]))
			continue;

		const Stats& stats = in.stats[i];
		const unsigned int confirmed = stats.hits + stats.misses;
		const unsigned int attempts  = confirmed + stats.ambiguous;

		hit_rate[i] = PosteriorHitRate(stats);

		const float explore = explore_damping * in.explore_scale
			* std::sqrt(log_total / (float)(attempts + 1));

		const int   tie_rank = (((i - in.rotation) % n) + n) % n;
		const float tie      = (float)(n - tie_rank) * 0.0001f;

		exploit[i]    = hit_rate[i] + (std::max)(0.f, in.evidence[i]);
		individual[i] = exploit[i] + explore + tie;

		out.score_by_candidate[i] = individual[i];
		order[count++]            = i;
	}

	if (count == 0)
		return out;

	// Highest individual score first; deterministic on ties.
	std::sort(order.begin(), order.begin() + count, [&](int a, int b) {
		if (individual[a] != individual[b])
			return individual[a] > individual[b];
		return a < b;
	});

	struct Cluster {
		int           anchor = -1;
		std::uint32_t mask   = 0;
		int           size   = 0;
		float         bonus  = 0.f;
	};
	std::array<Cluster, N> clusters{};
	int cluster_count = 0;

	// Anchor-based greedy clustering. Members must sit within cluster_deg of the anchor
	// itself, so a chain of candidates cannot drift the cluster across a wide arc.
	for (std::size_t k = 0; k < count; ++k) {
		const int a = order[k];
		if (out.cluster_of[a] != -1)
			continue;

		const int id = cluster_count++;
		Cluster& cluster = clusters[id];
		cluster.anchor = a;
		cluster.mask   = 1u << a;
		cluster.size   = 1;
		out.cluster_of[a] = id;

		for (std::size_t m = k + 1; m < count; ++m) {
			const int j = order[m];
			if (out.cluster_of[j] != -1 || AngleDistance(in.yaw[a], in.yaw[j]) > in.cluster_deg)
				continue;

			out.cluster_of[j] = id;
			cluster.mask |= 1u << j;
			++cluster.size;

			// Only independent support above the uninformed prior counts as agreement,
			// so a member with a poor record cannot prop the cluster up.
			const float support = (std::max)(0.f,
				(hit_rate[j] - 0.5f) + (std::max)(0.f, in.evidence[j]));
			cluster.bonus += 0.25f * support;
		}

		cluster.bonus = (std::min)(cluster.bonus, 0.6f);
	}

	out.cluster_count = cluster_count;

	// Pick the winning cluster (exploration included, so unsampled angles still get tried).
	int   winner       = 0;
	float winner_score = std::numeric_limits<float>::lowest();
	for (int c = 0; c < cluster_count; ++c) {
		const float score = individual[clusters[c].anchor] + clusters[c].bonus;
		if (score > winner_score) {
			winner_score = score;
			winner       = c;
		}
	}

	// Confidence: softmax over exploit-only cluster scores.
	float max_exploit = std::numeric_limits<float>::lowest();
	for (int c = 0; c < cluster_count; ++c)
		max_exploit = (std::max)(max_exploit, exploit[clusters[c].anchor] + clusters[c].bonus);

	float partition = 0.f, chosen = 0.f;
	for (int c = 0; c < cluster_count; ++c) {
		const float weight = std::exp(
			((exploit[clusters[c].anchor] + clusters[c].bonus) - max_exploit) / in.softmax_temp);
		partition += weight;
		if (c == winner)
			chosen = weight;
	}

	const Cluster& won   = clusters[winner];
	const float    share = partition > 0.f ? chosen / partition : 0.f;

	out.best         = won.anchor;
	out.yaw          = WrapDegrees(in.yaw[won.anchor]);
	out.score        = winner_score;
	out.cluster_mask = won.mask;
	out.cluster_size = won.size;
	out.confidence   = std::clamp(share * (0.4f + 0.6f * hit_rate[won.anchor]), 0.f, 1.f);

	return out;
}

} // namespace resolver_score
