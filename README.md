# Supremacy Reborn

A modernized C++20 refactoring of the legacy 2018 CS:GO codebase, reorganized into clean modular subsystems for educational research and legacy build preservation.

---

## Original Project Background & Notes

> *The following is preserved from the original Supremacy release:*
>
> Supremacy Counter-Strike: Global Offensive cheat, originally by [interwebz.cc](https://interwebz.cc/). Good for learning, everything is commented. Open Source.
>
> Since the source has been going around awhile, and people thinking they're cool because they have this source I decided to release it. It's 90% a skeet paste, and the source should be good for people to learn from.
>
> Another thing is, people were literally trying to sell this source, and sell cheats based from this. If you do that, you're basically scamming people, don't do that, thanks.
>
> NOTE: Compile in Release x86 -- some morons need this information.
>
> The cheat was mainly composed of getting skeet users to dump the cheat modules, and then reversing the cheat(skeet), and implementing their functions into Supremacy. The menu was designed to make esoterik mad, and ultimately ending up cracking the cheat due to lack of modern security.

---

## Project Structure

The project has been organized into modular subsystems:

- **[`core/`](core/)**: Core client orchestration, entrypoint (`entry.cpp`), global state (`csgo.cpp`), master includes (`includes.h`), and feature implementations.
- **[`sdk/`](sdk/)**: Source Engine SDK structures, interfaces, mathematical libraries (`mathlib.h`), entity definitions, and engine memory allocators.
- **[`hooks/`](hooks/)**: Virtual Method Table (VMT) hooks, Windows procedure handlers (`wndproc.cpp`), and client/engine detours.
- **[`menu/`](menu/)**: GUI engine, interactive widgets (checkboxes, sliders, dropdowns, color pickers), and configuration system.
- **[`util/`](util/)**: Memory pattern scanning, hashing, string encryption (`xorstr.h`), and third-party libraries (`json.h`, `tinyformat.h`, `base64.h`).

## Build Requirements

- **Toolchain**: Visual Studio 2022 / 2026 Build Tools (v143 or v145 toolset)
- **Language Standard**: ISO C++20 Standard (`/std:c++20`)
- **Target Configuration**: `Release | x86` (Win32 dynamic library)
- **Windows SDK**: Windows 10 / 11 SDK (10.0+)

### Building from Command Line (MSBuild)

Run from a Developer Command Prompt or PowerShell:

```bash
msbuild supremacy_csgo.sln -p:Configuration=Release -p:Platform=x86
```

The compiled binary will be placed at:
```text
output/Release/csgocheat.dll
```

## Resolver Angle History

The existing per-player lag-record deque (up to 256 samples) now also preserves the
received network eye angles and lower-body yaw separately from the resolver-mutated
animation angles. Each new simulation record derives eye-yaw/LBY deltas and simulation
tick spacing from the previous non-dormant record.

The Aimbot tab's `resolver debug (console)` checkbox prints one
`anglehist` line per new enemy simulation sample and adaptive candidate diagnostics.
The logger reports network observations; it does not claim that network eye yaw is the
server's actual hitbox orientation.

The standing resolver ranks eight angle candidates using received history (eye-yaw/LBY
deltas and simulation spacing) plus per-enemy shot feedback. It uses a smoothed hit
rate and a bounded exploration term, so one early result cannot permanently lock a
candidate. The selected candidate is copied into the shot record at fire time.
An impact ray that does not intersect the stored client pose is treated as ambiguous,
not automatically labelled as spread: a resolver-pose mismatch, record timing, aimpoint,
or spread can all explain it. Ambiguous results rotate the standing candidate and reduce
repeat exploration without being counted as confirmed resolver misses. Matching
`player_hurt` events confirm hits and reverse a provisional miss for that same shot.

The Aimbot tab now exposes four saved options:
- `adaptive resolver`: enables the log-driven standing candidate selector.
- `resolver debug (console)`: prints angle-history and candidate-selection diagnostics.
- `show angle history panel`: displays a live on-screen panel with the latest three
  received pitch/yaw/LBY samples per active enemy, their deltas, and the current
  client-side resolved angles/candidate feedback.
- `resolver file log (txt)`: appends timestamped raw/resolved angle samples, all eight
  candidate yaw scores and hit/miss/ambiguous counts, plus shot outcome classifications
  to `resolver_debug.txt` in the game's current working directory. The full path is
  printed to the console when the log first opens.

The panel and file log distinguish received network angles from resolver-mutated
animation angles.
Moving and airborne resolver paths retain their existing handling.

### Foot-yaw sources, clustering and confidence

Two independent foot-yaw observations feed the adaptive resolver, each with its own candidate
id and its own learned hit rate:

- `SPOT_SERVER` (candidate 8): the `angle_y` of `CS_UM_ProcessSpottedEntityUpdate`, stored in a
  per-slot 128-entry history ring that keeps filling while the enemy is dormant. Weighted by age,
  origin consistency and yaw stability. **Verify this on your server before trusting it** - see
  "Validating the spotted yaw" below.
- `FOOT_CLIENT_ANIM` (candidate 9): the foot yaw from a persistent *shadow* animstate advanced with
  the raw received inputs only. `UpdateAnimations` replays each record twice from the same
  checkpoint: once with raw inputs (this becomes the shadow state that persists), once with the
  resolver-selected angle (this produces the stored poses and never persists). Confidence is lower
  and drops when the shadow state has no continuous history (new life, dormancy gap).
  Set `RESOLVER_SHADOW_ANIMSTATE` to `0` in `core/aimbot.cpp` to restore the old behaviour.

Candidate scoring lives in `core/resolver_scoring.h` (no engine dependencies):

- Unavailable candidates are excluded, never given a sentinel score.
- Candidates within 6 degrees of each other merge into a cluster. The cluster is scored by its best
  member plus a bounded bonus for members with independent support, so agreeing sources reinforce
  each other instead of splitting exploration shots.
- Each foot-yaw source's evidence is multiplied by its learned reliability against that enemy
  (0.1x .. 1.5x), so a source that keeps missing loses influence automatically.
- Exploration is damped once some candidate has proven itself, so an untried angle with no
  supporting evidence cannot displace it after a few shots.
- Every record stores a normalized confidence: a softmax share over exploit-only cluster scores,
  scaled by the winner's hit rate. Exploring a weak cluster reports low confidence.
- A shot's outcome (hit / miss / ambiguous) is credited to every candidate in the fired cluster.

Logs report `foot_src=SPOT_SERVER | FOOT_CLIENT_ANIM | SPOT_SERVER+FOOT_CLIENT_ANIM | FOOT_NONE`,
cluster size/mask, per-candidate scores, and confidence.

Unit tests: `g++ -std=c++20 -Wall -Wextra -Icore tests/resolver_scoring_test.cpp -o scoring_test && ./scoring_test`

### Validating the spotted yaw

Nothing in this repo proves that the radar `angle_y` equals the server's foot (abs) yaw. On a
server you control, log the server-side abs yaw of each player next to the `SPOTTED_FOOTYAW` line
for that player (same tick) and check that they agree to within the 1-degree quantization. If
they don't, the `SPOT_SERVER` candidate will learn a poor hit rate and be down-weighted on its own,
but you will have wasted shots getting there.

## Changelog & Modernization Notes

### Version 2.0
- **Modern C++20 Compliance**:
  - Upgraded compiler language standard to `/std:c++20`.
  - Replaced legacy allocator calls with `std::allocator_traits` in third-party and container utilities.
  - Resolved C++20 keyword conflicts (renamed reserved `default` identifier and `xor` namespace).
  - Fixed CRT `<cmath>` collision by renaming project math header to `mathlib.h`.
  - Enforced two-phase template lookup compliance for `CUtlVector` / `IMemAlloc`.
  - Fixed union initialization and reference-to-temporary bugs.
- **Modular Subsystem Refactoring**:
  - Migrated 145 flat source and header files into categorized subsystem folders (`core`, `sdk`, `hooks`, `menu`, `util`).
  - Preserved complete Git tracking and rename history.
  - Configured project include paths to guarantee clean resolution across all translation units.
