// Standalone tests for core/resolver_scoring.h (no engine or Windows headers needed).
//
//   g++ -std=c++20 -Wall -Wextra -I../core resolver_scoring_test.cpp -o scoring_test && ./scoring_test
//   cl /std:c++20 /EHsc /I..\core resolver_scoring_test.cpp
#include "resolver_scoring.h"

#include <cstdio>
#include <cstdlib>

using namespace resolver_score;

constexpr std::size_t kN = 15; // matches RESOLVER_CANDIDATE_COUNT.

static int g_failed = 0;
static int g_checks = 0;

#define CHECK(cond)                                                              \
	do {                                                                         \
		++g_checks;                                                              \
		if (!(cond)) {                                                           \
			++g_failed;                                                          \
			std::printf("FAIL line %d: %s\n", __LINE__, #cond);                  \
		}                                                                        \
	} while (0)

static Input<kN> make(std::initializer_list<std::pair<int, float>> candidates) {
	Input<kN> in;
	for (const auto& [id, yaw] : candidates) {
		in.valid[id] = true;
		in.yaw[id]   = yaw;
	}
	return in;
}

static void test_unavailable_candidates_are_excluded() {
	// Candidate 3 has a perfect record but is unavailable; it must never win.
	auto in = make({ { 0, 10.f }, { 1, 100.f } });
	in.stats[3].hits = 50;
	in.evidence[3]   = 5.f;
	in.yaw[3]        = 55.f;

	const auto out = Evaluate(in);
	CHECK(out.best == 0 || out.best == 1);
	CHECK(out.cluster_of[3] == -1);
	CHECK(out.score_by_candidate[3] == std::numeric_limits<float>::lowest());
	CHECK((out.cluster_mask & (1u << 3)) == 0);
}

static void test_no_candidates() {
	const auto out = Evaluate(Input<kN>{});
	CHECK(out.best == -1);
	CHECK(out.confidence == 0.f);
	CHECK(out.cluster_mask == 0);
}

static void test_non_finite_yaw_is_ignored() {
	auto in = make({ { 0, std::numeric_limits<float>::quiet_NaN() }, { 1, 40.f } });
	const auto out = Evaluate(in);
	CHECK(out.best == 1);
	CHECK(out.cluster_of[0] == -1);
}

static void test_cluster_merges_close_candidates() {
	// Server (8) and client (9) estimates 4 degrees apart reinforce each other.
	auto in = make({ { 8, 30.f }, { 9, 34.f }, { 4, 170.f } });
	in.evidence[8] = 1.0f;
	in.evidence[9] = 0.15f;

	const auto out = Evaluate(in);
	CHECK(out.best == 8);
	CHECK(out.cluster_size == 2);
	CHECK((out.cluster_mask & (1u << 8)) != 0);
	CHECK((out.cluster_mask & (1u << 9)) != 0);
	CHECK((out.cluster_mask & (1u << 4)) == 0);
	CHECK(out.cluster_count == 2);
}

static void test_cluster_wraps_around_180() {
	// 179 and -179 are only 2 degrees apart on the circle.
	auto in = make({ { 0, 179.f }, { 2, -179.f }, { 4, 0.f } });
	const auto out = Evaluate(in);
	CHECK(out.cluster_of[0] == out.cluster_of[2]);
	CHECK(out.cluster_of[0] != out.cluster_of[4]);
}

static void test_clusters_do_not_chain() {
	// 0, 5, 10, 15: each neighbor is within 6 degrees, but only members near the
	// anchor may join. The cluster must not stretch across the whole chain.
	auto in = make({ { 0, 0.f }, { 1, 5.f }, { 2, 10.f }, { 3, 15.f } });
	in.evidence[0] = 1.f; // anchor.
	const auto out = Evaluate(in);
	CHECK(out.cluster_count >= 2);
	CHECK(out.cluster_of[0] != out.cluster_of[3]);
}

static void test_agreement_beats_lone_equal_candidate() {
	// Two identical-looking options; the one backed by an agreeing second source wins.
	auto in = make({ { 0, 90.f }, { 8, -90.f }, { 9, -87.f } });
	in.evidence[0] = 0.5f;
	in.evidence[8] = 0.5f;
	in.evidence[9] = 0.5f;
	in.stats[9].hits = 3; // agreeing member has a track record.

	const auto out = Evaluate(in);
	CHECK((out.cluster_mask & (1u << 8)) != 0);
	CHECK((out.cluster_mask & (1u << 9)) != 0);
}

static void test_poor_member_does_not_prop_up_cluster() {
	// A member with a bad record and no evidence contributes no agreement bonus.
	auto in = make({ { 8, 20.f }, { 9, 22.f } });
	in.evidence[8]    = 0.5f;
	in.stats[9].misses = 12;
	const auto with_bad = Evaluate(in);

	auto alone = make({ { 8, 20.f } });
	alone.evidence[8] = 0.5f;
	const auto solo = Evaluate(alone);

	CHECK(std::fabs(with_bad.score - solo.score) < 0.05f);
}

static void test_learned_unreliability_drops_source() {
	// Fresh server spotted yaw that has missed 10 times should lose to an angle that
	// has actually been landing hits.
	auto in = make({ { 8, 25.f }, { 0, 140.f } });
	const float fresh_confidence = 1.0f;

	in.stats[8].misses = 10;
	in.stats[0].hits   = 6;
	in.stats[0].misses = 2;

	in.evidence[8] = 1.5f * fresh_confidence * SourceReliability(in.stats[8]);
	in.evidence[0] = 0.2f;

	const auto out = Evaluate(in);
	CHECK(out.best == 0);

	// Same fresh data with a clean record steers selection.
	auto clean = make({ { 8, 25.f }, { 0, 140.f } });
	clean.evidence[8] = 1.5f * fresh_confidence * SourceReliability(clean.stats[8]);
	clean.evidence[0] = 0.2f;
	CHECK(Evaluate(clean).best == 8);
}

static void test_source_reliability_bounds() {
	Stats none;
	CHECK(std::fabs(SourceReliability(none) - 1.0f) < 1e-5f);

	Stats bad;
	bad.misses = 1000;
	CHECK(SourceReliability(bad) >= 0.1f - 1e-6f && SourceReliability(bad) < 0.15f);

	Stats good;
	good.hits = 1000;
	CHECK(std::fabs(SourceReliability(good) - 1.5f) < 1e-5f);
}

static void test_exploration_is_bounded_but_present() {
	// A candidate never tried eventually gets picked over a one-time winner that
	// keeps missing, but a candidate with a strong record is not abandoned instantly.
	auto in = make({ { 0, 10.f }, { 1, 100.f } });
	in.stats[0].hits = 8;
	in.stats[0].misses = 1;
	in.total_attempts = 9;
	CHECK(Evaluate(in).best == 0);

	in.stats[0].hits = 0;
	in.stats[0].misses = 9;
	in.total_attempts = 9;
	CHECK(Evaluate(in).best == 1);
}

static void test_confidence_is_normalized() {
	auto in = make({ { 0, 10.f }, { 1, 100.f }, { 2, -80.f }, { 3, 170.f } });
	in.evidence[0] = 2.f;
	const auto sure = Evaluate(in);
	CHECK(sure.confidence >= 0.f && sure.confidence <= 1.f);

	// Same winner, but with rivals of equal strength: confidence must be lower.
	auto split = make({ { 0, 10.f }, { 1, 100.f }, { 2, -80.f }, { 3, 170.f } });
	split.evidence[0] = split.evidence[1] = split.evidence[2] = split.evidence[3] = 2.f;
	const auto unsure = Evaluate(split);
	CHECK(unsure.confidence >= 0.f && unsure.confidence <= 1.f);
	CHECK(unsure.confidence < sure.confidence);

	// A lone candidate is not reported as certain without a track record.
	auto lone = make({ { 5, 0.f } });
	const auto single = Evaluate(lone);
	CHECK(single.confidence > 0.f && single.confidence < 0.8f);
}

static void test_exploring_weak_cluster_reports_low_confidence() {
	// Candidate 1 is unsampled so exploration may pick it, but a strong, proven
	// candidate 0 exists; confidence in the explored pick must be low.
	auto in = make({ { 0, 10.f }, { 1, 100.f } });
	in.stats[0].hits = 20;
	in.stats[0].misses = 1;
	in.total_attempts = 5000;
	in.evidence[0] = 1.f;
	const auto out = Evaluate(in);
	if (out.best == 1)
		CHECK(out.confidence < 0.35f);
	else
		CHECK(out.confidence > 0.5f);
}

static void test_tie_break_rotates() {
	auto in = make({ { 0, 10.f }, { 1, 100.f }, { 2, -100.f } });
	bool seen[3] = {};
	for (int r = 0; r < 15; ++r) {
		in.rotation = r;
		const int best = Evaluate(in).best;
		CHECK(best >= 0 && best < 3);
		seen[best] = true;
	}
	CHECK(seen[0] && seen[1] && seen[2]);
}

static void test_deterministic() {
	auto in = make({ { 0, 10.f }, { 4, 12.f }, { 8, -150.f } });
	in.evidence[8] = 0.7f;
	const auto a = Evaluate(in);
	const auto b = Evaluate(in);
	CHECK(a.best == b.best);
	CHECK(a.cluster_mask == b.cluster_mask);
	CHECK(a.confidence == b.confidence);
}

int main() {
	test_unavailable_candidates_are_excluded();
	test_no_candidates();
	test_non_finite_yaw_is_ignored();
	test_cluster_merges_close_candidates();
	test_cluster_wraps_around_180();
	test_clusters_do_not_chain();
	test_agreement_beats_lone_equal_candidate();
	test_poor_member_does_not_prop_up_cluster();
	test_learned_unreliability_drops_source();
	test_source_reliability_bounds();
	test_exploration_is_bounded_but_present();
	test_confidence_is_normalized();
	test_exploring_weak_cluster_reports_low_confidence();
	test_tie_break_rotates();
	test_deterministic();

	std::printf("%d checks, %d failed\n", g_checks, g_failed);
	return g_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
