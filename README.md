# NetcodePlus

A UT4 plugin focused on improving netcode feel and adding new game modes for competitive Unreal Tournament 4.

Built on UE4 4.15 (UT4 fork, CL-3525360). Targets up to 720Hz on modern hardware.

**Current build: 329** (latest update December 23, 2026). Players install NetcodePlus and stay current through the
**[UT Community Launcher](https://github.com/jmortley/netcodeplus-launcher)** — it keeps the client DLL and
the game-mode content paks up to date, so there's nothing to hand-copy. Running a server? The companion
**[Server Admin Guide](SERVER-ADMINS.md)** has the full install / cvar / ruleset reference.

## What it does

NetcodePlus replaces stock UT4's hit registration and projectile prediction with a hybrid lag-compensation system inspired by UTComp's NewNet, with added performance optimizations for high-refresh-rate displays. It also ships several new game modes and quality-of-life improvements built on top of that netcode layer.

## Features

### Aim Trainer (329)

An opt-in practice mode with real animated UT character targets. It does not
enable aim assistance and changes nothing in other modes.

- **Thirteen 60-second scenarios** — Link tracking (and a harder variant),
  headshots behind cover, instagib / Sniper-LG / SACTF pop-ups, airborne
  targets (instagib, Sniper-LG, SACTF, rockets), Flak Hexagon and Shock Defense.
  Each has a fixed-position board and an optional **movement practice** board
  (press **M**).
- **Start it** — the launcher's **AIM TRAINER** button, or from the game's main
  menu open the console and enter `aimtrain`. It runs standalone: no hub, login
  or server is needed. The current **NCWepMut content pak** must be installed
  (the launcher keeps it current).
- **Controls** — pick a scenario with the mouse or **1–9, 0, minus**; **Enter**
  starts; **R** restarts (rebindable under F5 > Home > Aim Trainer); **F6**
  returns to the picker.
- **Leaderboards** — the picker and results screen show the UT4Stats top 10 for
  the selected scenario. Signed-in players can save complete standalone runs to
  the local-run board; approved servers save to their own board. Practice works
  offline, and the results screen says whether a run was saved.

See [Aim Trainer setup and scoring](Docs/AimTrainer329.md) for every scenario's
scoring rule, the server setup and approval, and the validation limits.

### Netcode

- **Click-frame shots (December 2026)** — the instagib rifle, sniper rifle and Shock primary fire with the view your screen showed on the frame you pressed fire. Before, a shot could use slightly later mouse movement than the screen showed, so a flick right after the click could pull it off the target. The client sends that frame's view beside the normal fire request, and the server applies it only after its own checks; otherwise the shot takes the normal path. Active when both the server and the player have the December 2026 build; older peers mix safely and fall back. The gain is largest up to about 80 ms ping; around 120 ms shots register about as often as before. Based on the click-frame shooting [InstaGibPlus](https://github.com/rxut/InstaGibPlus) added for UT99 in December 2026, rebuilt for UE4. Switches: `ncp.FrameShot`, and `ncp.FrameShock` for regular Shock primary.
- **Server order check (December 2026)** — before a hit from those weapons is awarded, the server re-checks it at the shooter's full round-trip time against solid world and nearer players, using each player's recorded movement and slide posture. A hit past a wall edge or through another player is refused. `ncp.OrderPolicy` (default 5).
- **Faster ground movement updates (December 2026)** — while you hold one of those weapons, run on the ground and have a net rate of 72000 or more, the client sends movement about every 8 ms instead of every 25 ms, so the server's history of where you were is fresh when someone shoots at you. Client-side, `ncp.FrameFastMoves`.
- **Teleporter-aware position history (December 2026)** — rewinding a target to the instant it took a teleporter uses the arrival side, never a point on the line between the two ends.
- **Sliding-head validation (December 2026)** — sniper headshots on a sliding player are validated against the slide posture at the shot's time, and a sliding player's head nearer along the ray takes or blocks the shot.
- **Server-side capsule rewind for hit validation** — every shot is validated against rewound target capsules at the time of fire, scaled by ping. Players at 100ms ping get the same shot effectiveness as players at 20ms.
- **Tiered projectile rewind compensation** — full half-RTT rewind below 100ms ping, linear scale-down to 50% by 150ms, hard cliff above. Prevents extreme-ping shooters from getting unfair compensation while keeping mid-ping play fair.
- **Split prediction system** — visual prediction (0ms) is decoupled from hit validation (~120ms ping-based), so players see enemies in real-time while shots are validated against rewound positions.
- **Bidirectional time-search** — when primary rewind misses on a client-claimed target, the server searches ±45ms in 15ms steps (rungs ±15 / ±30 / ±45, now uniform across every hitscan weapon) to catch hits inside the network jitter window.
- **HitScan padding for moving targets** — claimed targets get +40 units of capsule padding at fire time (`ncp.HitscanPrimaryPadding`; 10 units stationary), compensating for tight UT4 hitboxes vs. visible mesh silhouette.
- **Unclaimed-hit render check (new in 328)** — the counterweight to all of the above. Rewind and padding are generous by design, and at high ping that generosity could hand a shooter a hit their own client never thought was a hit ("gifted shots"). The server now reconstructs what the shooter actually had *rendered* at fire time and rejects hits the client never claimed. On by default (`ncp.UnclaimedRenderGate`); if honest aim is ever demoted, widen `ncp.UnclaimedRenderSlack` rather than disabling the gate.
- **Slide posture grace (new in 328)** — a floor slide shrinks the server capsule the same frame it starts, but a remote shooter keeps seeing a standing body for one replication interp plus the animation blend, so shots through the visible torso were server-side air. Validation now accepts the standing envelope for the first `ncp.SlideGraceMs` (250ms) of a slide. Rewind reconstructs *where* a target was, never *what shape* it was — this closes that gap for the one posture change fast enough to matter.
- **Slide posture history (Hotfix 10)** — the server now records capsule *posture* (slide state + height) beside its position history, so rewound hitscan validation rebuilds the exact capsule at the shot's epoch in **both** directions: a target standing at your shot's time is no longer validated slide-shrunk because they slide *now*, and a proven mid-slide target earns one extra validation rung with **zero** search padding (`ncp.HitscanSlideSearchExtraMs`, ≤15ms, never beyond existing server tolerance). Fail-closed: no provable posture bracket → the established policy applies unchanged.
- **Transactional fire events** — every shot has a unique event index for client/server agreement; resend queue protects against unreliable RPC loss.
- **Strict tap-fire enforcement** — tap-mashing the fire button can no longer fire faster than holding it. Click queueing via retry timer means responsiveness is preserved.
- **Held rocket refire integrity (Hotfix 10)** — holding rocket primary now fires at exactly click cadence. A strict client cooldown check was eating anchored refire-timer boundaries (each eaten boundary = a whole extra interval); the fix forgives only provable boundary jitter (≤40ms, bounded by what the server already tolerates) — server validation unchanged. Community report [#6](https://github.com/jmortley/NetcodePlusUT4/issues/6).
- **Trade-kill grace period** (200ms) — fire RPCs in flight when the shooter dies still register, so reciprocal kills count.
- **Held-fire retry across weapon modes** — holding primary right after a shock ball (or across a fast weapon switch) used to eat the input, because the press landed inside the other mode's firing cycle and was dropped with no retry; the request is now re-queued to fire at the cycle's end. Client-side, on by default (`ncp.CrossModeRetry`, kill-switch `0`).
- **Client-side hit detection (CSHD) for link gun beam** — predictive damage with server sanity-trace validation. Less laggy at high ping without giving the client total authority.
- **Quake-style LG accuracy** — stock UT4 ticks `NAME_LinkShots` once per trigger pull, so sustained-beam Hits/Shots ratios explode past 1000%. NetcodePlus adds `NAME_LinkBeamShots` (one per refire interval, server-only) and rate-matches the hit increment via a per-interval flag (`bHitDuringCurrentRefireInterval`). Result: Hits ≤ Shots is mathematically guaranteed, scoreboards / HUD widgets show meaningful 30-70% accuracy in normal play instead of always 100%.

### Performance / High-FPS Support

- **Frame-rate-independent overlay throttle** — 60Hz time-based dirty-marking on character overlay meshes regardless of render rate (works at 480, 720, uncapped).
- **Overlay visibility cull** — armor / UDamage / spawn-protection overlays skip rendering when target is off-screen, occluded, or beyond ~55m; local viewpoints are shared once per frame and visibility decisions are capped at 120 Hz. Significant FPS gain in scrum-heavy modes (Wipeout).
- **Friendly-target probe cap** — the visual-only crosshair/name trace is capped at 240 Hz during normal aiming, with immediate refreshes for camera cuts, view-target changes, and large pose jumps.
- **Per-team collision delta refresh** — detects changes at 90 Hz but mutates capsule ignore lists only when a teammate's collision eligibility changes.
- **Spawn-protection material loop bypass** — cleared per-tick state-transition flag instead of every-frame BodyMI loop (~27K calls/sec saved at 480fps).
- **Shock ball drift correction** — high-FPS floating-point velocity drift snapped back to original fire direction per-tick on zero-gravity projectiles.
- **Spectator rotation smoothing** — separate interp speed for remote pawns to prevent jitter at high refresh rates.
- **Configurable projectile tick rate** — `ut.ProjectileTickRate` console var, 120-720 Hz range.
- **Adjusted character movement smoothing values** — tuned for 480-720fps display rates.

**328 frame-time batch** — a caching and rate-limiting pass across the hottest per-frame paths, aimed at deleting the slow frames rather than raising the average:

- **Hot scoreboard/HUD path caching** — repeated actor searches, roster sorting, number-to-string formatting, and font measurement are cached instead of recomputed every frame; QuickStats health/armor arcs reuse their geometry.
- **Change-gated material writes** — armor and Shock ammo material parameters update only when the displayed value actually changes (previously rewritten every visible frame).
- **Weapon-screen update caps** — Shock and NCP Link in-weapon screens tick at 30 Hz instead of following uncapped FPS.
- **Deferred F5 asset discovery** and less-frequent TacCom/outline cleanup sweeps, with the same recovery coverage.
- **Character Overlay Distance presets** — F5 → Home → Performance: Performance (3000), Balanced (4500), Full (6500, default); lower settings drop distant character overlays sooner in busy scenes.

Community-measured on the same box, 327 → 328 (CapFrameX, 9850X3D): average 646 → 706 (+9%), 1% lows 473 → 535 (+13%), 0.1% lows 400 → 468 (+17%), minimum 108 → 367 — the deep-stutter frame class is effectively gone, and capped runs now pin their limiter. Gains target frame-time *consistency*; exact numbers vary by system and scene.

**329 HUD batch (December 2026):**

- **Link Gun screen** — repaints only when what it shows changes (number, colour or kill image).
- **ElimPlus HUD and scoreboard images** — each PNG is decoded once and shared between its colour variants.
- **Rating lookups, ready-up and spectator prompts** — cached keys and text are reused instead of being rebuilt every frame.

### NetcodePlus Weapons

All weapons inherit lag-compensated hit detection by default. Subclasses provide weapon-specific behavior on top:

| Class | Purpose |
|-------|---------|
| `AUTPlusShockRifle` | Shock primary/alt with combo support, screen-texture ammo display |
| `AUTPlusSniper` | Sniper with rewound headshot detection + Impressive streak tracking |
| `AUTPlusFlakCannon` | Flak primary (shards) and alt (shell) with rewind validation |
| `AUTPlusWeap_RocketLauncher` | RL with charged-state transactional fire + force-fire-on-death |
| `AUTWeap_LinkGun_Plus` | Link gun with CSHD beam damage + reliable yoink |
| `AUTWeap_LinkGun_NCP` | Stock-authoritative Link Gun; stock rapid plasma path + rewound beam trace |
| `AUTWeap_Minigun_Plus` | Minigun with rewind via virtual dispatch |
| `AUTWeap_Enforcer_Plus` | Enforcer with body-shot rewind, preserves dual-wield |
| `AUTPlusProj_Rocket` | Rocket projectile with rewind hit validation |
| `AUTPlusProj_FlakShell` | Flak shell projectile |
| `AUTPlusProj_ShockBall` | Shock ball with stuck-detection, drift correction, fake/real convergence |

### Game Modes

- **Optional UTComp-style player ready-up** — set `[NetcodePlus] bUsePlayerReadyUp=True` on the server to replace host-controlled match start across all NCPlus modes. Active human players open F5 and choose Ready/Not Ready while continuing to practice; spectators and bots do not block start. When everyone is ready, the normal final countdown begins and readiness locks — nobody can unready or cancel it unless the server becomes empty.

- **NCPlusCTF** — Capture the Flag with adopted NewCTF advantage/OT mechanics, instant-end on flag-home, 5-min OT cap, ping-compensated spawning. Used for both regular CTF and iCTF (instagib).
  - HUD scorebar shows count-up overtime clock with "Overtime" label (replicated via `ANCPlusCTFOTInfo`); spectator list deduplicates the engine's stock count text.
  - **Size-keyed respawn** — `MaxPlayers <= CTFSmallGameMaxPlayers` (default 2 = 1v1 / w00t) uses `CTFRespawnWaitSmall` (1.0s); larger uses `CTFRespawnWait` (1.5s). Works for bot-hosted PUGs and hub rulesets without anyone needing `?RespawnWait`. This is ordinary weapon CTF only: saCTF and iCTF use a fixed 1.0s from the first live start, whatever the size.
  - **`mutate warmup`** — warmup-only roam mode (`AWarmupRoamMutator`, auto-added). Toggles invulnerability + disables firing on the calling player so they can learn the map without dying or fragging others. Re-asserted on respawn; stripped from everyone the instant the match leaves `WaitingToStart`, so it can never carry into live play.
  - **Warmup spawn markers** (`ncp.WarmupSpawns`, default on) — during warmup only, team-colored markers sit on the map's spawn points with a facing tick and a distance label, a learning aid for approach/pre-aim lanes. They disappear the instant the match starts.
  - **Flag-status indicators and banners** (`UNCPlusHUDWidget_CTFFlagStatus`) — nchud can hide the carrier and missing-base world icons together, while retaining carrier position/scale/opacity controls. The yellow "You have the flag!" banner and new red "Enemy has your flag, recover it!" banner remain independently positionable/hideable/colorable/styleable.
  - **iCTF own-beam toggle** — F5 → iCTF → Show Own Beam hides only the local/viewed first-person beam; muzzle flash, impact, audio, normal shock beams, and other players' beams remain visible.
  - **Crosshair flag-grab flash suppressed** by default (the engine's team-colored flag that pops over the crosshair for 3s after a grab). Opt back in via nchud → CTF section. Implemented as a `LastFlagGrabTime` save/restore around `Super::DrawHUD()` — touches only the one flash path, no other side effects.
- **NCLeagueDuel** — Strict 1v1 with paired-weapon first-spawn fairness:
  - Map's weapon pickups grouped into pairs (Sniper↔Shock, Rocket↔Flak, Mini↔Link); first-spawn picker assigns A and B from the same pair so neither player gets a weapon-class advantage out of the gate.
  - Shield-belt-adjacent PlayerStarts excluded from first-spawn while the belt is active.
  - 1v1 Glicko-2 ratings persisted in `NCRatingDuel` (Mods.db). Match-end pushes per-player pre/post ELO + delta.
  - Scoreboard: K/D, Quake-style LG accuracy column, total damage, and a 4-icon armor-pickup row (Belt/Vest/Pads/Helm) with anti-timing reveal delay (4s hold per armor type, instant on damage / match reset).
- **NCShaftArena** — 1v1 link-gun-only beam fight, win-by-2:
  - Shaft-only loadout (BP weapon class, configurable via Mod.ini `[NCShaftArena] WeaponClass=...`).
  - Always-on vampirism (`SiphonPercent=0.5`, `HealCap=199`) — shaft hits heal the attacker.
  - Glicko-2 1v1 ratings in `NCRatingShaftArena`.
  - Link-pull yoink disabled (no "GET OVER HERE"), pickup timers stripped (no respawn-ring world spam).
- **ElimPlus** — Round-based 4v4 team elimination, formerly TeamArena. Full competitive scoring stack:
  - Vendored TeamGlicko-2 ratings (per-player Rating / RD / Sigma persisted in `Saved/Mods.db`), per-round in-memory updates, frozen display ELO during a match → animated count-up at match end on the portrait HUD chip (green/red color tween).
  - **Carry-aware lobby-impact blend** — per-round PPR (Kills + Damage/100, no deaths — matches the community PPR board) z-scored across BOTH teams, blended into the Glicko update via `eff = 0.9·logistic(2.5·z) + 0.1·W/L`. Within-team performance scaling alone could only ever dampen the W/L delta (never flip its sign), so good players plateaued near the seed (~1600). The blend rescues a hard carry from a losing team and discounts a passenger on a winning team. Validated offline on 90k PHX Abs-Elim + UTPugs ElimPlus matches: Spearman 0.937 vs the community PPR board. Wipeout uses the same blend.
  - `PickBalancedTeam` override + full pre-match `TeamBalancer` rebalance at `HandleMatchHasStarted` (fires after engine bot-fill so the pool is complete). Respects `?BalanceTeams=true/false` URL flag.
  - Custom Canvas-drawn pre-match team-preview overlay with team rosters + ELOs + team-strength totals (replaces unreliable scoreboard auto-show).
  - Bot-match cap (±5 ELO) for matches where the human never faced human opposition. Skips never-played connections (e.g. a player who joined and left before spawning) at flush.
  - **Recentre guard** (`ncp.ElimPlusRecentre`, default on) — the per-round blend is not zero-sum and used to sink a hub's whole ladder (~100 points a month for regulars). At match end each rated player now gets a small per-round step (capped at 0.3) that holds the hub's active established pool at the 1400 seed. A hub whose ladder had already sunk gets a one-time baseline by itself: one whole-number shift, recorded in Mods.db and applied when ratings are read, so stored ratings are never rewritten. See SERVER-ADMINS §12.3.
  - Lifetime PPR persistence (`TotalPoints` + `RoundsPlayed` columns in `NCRatingElimPlus`, queryable via sqlite).
  - Match-winning-kill instant replay via `ClientPlayInstantReplay` with conditional 7s EndGame delay (skipped in standalone PIE).
  - Hidden-while-respawning portrait visuals + last-man-standing pulse.
  - Optional **anti-camp** watch (server-tunable, default on) — flags a player who holds a tight box too long; detection is C++, the warn/response is Blueprint. Retune or disable via `[NetcodePlus] ElimEnableAntiCamp` / `ElimCampThreshold` / `ElimCampCheckInterval` / `ElimCampWarnCooldown` (SERVER-ADMINS §5).
- **Wipeout** — Team elimination with respawn waves, portrait-strip HUD, side-by-side scoreboard with player portraits, K/D + B/A tracking, sudden death OT, alternating-team-first round spawning. Same carry-aware Glicko blend as ElimPlus.
  - **Reconnect life-state repair:** after an allowed spawn, verify live possession before clearing stale eliminated/respawn flags and restoring the player's input and camera through existing controller RPCs. This prevents a restored PlayerState from leaving an alive crash-rejoining player in spectator UI. A bounded check in the existing one-second spectator sweep recovers the same contradiction, and delayed spectate callbacks cannot take a live pawn away. Actual spectators, queued respawns, eliminated players and end-of-round cameras keep their existing handling. Server plugin update only; no Blueprint controller replacement or 328 protocol change.
- **ShockDom** — 4v4 Shock-Domination (3 control points). Includes match clock HUD, opposing-side cluster spawning at match start, configurable scoring tick.

### Spawn System (Wipeout + ElimPlus)

Both team-elimination modes share the same spawn picker:
- Multi-axis side detection at map load — five candidate splits (E-W, N-S, two diagonals, principal eigenvector of the spawn covariance), pick whichever maximizes the minimum cross-team distance.
- Per-team curated pool of N spawns (N = team size, currently 4) sorted by distance from the other side's centroid.
- Dynamic per-player scoring at spawn time within the pool: cluster teammates, separate from enemies, hard floor at `MinimumEnemySpawnDistance` (3600u default), occupancy check.
- 3-tier fallback: curated pool → curated best-of-bad (relax enemy threshold) → entire-map best-of-bad. Never returns null.
- Capped enemy-distance bonus (5000u) so the score doesn't explode when no enemies have spawned yet (first team in a round).

### HUD Editor

On Windows game clients, the top right of the NCP scoreboard shows **Ping (ICMP)** to your current game server. One worker starts when the plugin loads and sleeps between IPv4 echoes. While the HUD is active it probes every two seconds, even with the scoreboard closed. The HUD reads the median of up to five successful replies without waiting. Changing connections clears the samples. A pending first reply, a last success over five seconds old, or unavailable ICMP gives **Packet RTT** instead. The worker finishes any pending echo before shutdown, with a requested timeout of one second. Editor and non-Windows clients always use Packet RTT. This readout has no effect on hit registration and needs no extra server port.

Run `NetStats` in the console to see **Packet RTT** above the network panel during play. To keep just the RTT visible, open `nchud` → **Optional Overlays** → **Packet RTT in play**, clear **Hide** and save. The `packet_rtt` layout entry controls the pinned readout.

Packet RTT measures the local connection's average packet acknowledgment time in milliseconds. It updates about once a second and includes game packet scheduling. A dash means the first sample is pending or acknowledgments have gone quiet. While spectating, the reading still belongs to your connection. Offline games and replays hide it. The Ping column, team averages and gameplay prediction continue to use their existing measurements.

NetcodePlus ships an in-game HUD layout editor (`SNCPlusHUDEditor`) with a live-preview JSON layout system that's not present in any official UT release.

- **Expanded spectator slideout for CTF/iCTF and Wipeout** — mode-specific match-stat columns alongside live health/armor and Wipeout respawn status. Uses the normal slideout controls; true spectators only. Toggle in F5 → Home → Spectator & Caster.
- **Independent flag brightness** — F5 → Force Models → Flag brightness, 1–5 (default 2; 1 is the original intensity). Adjusts recoloured CTF flags without changing player-model glow or flag meshes. [Details and verification checklist](docs/spectator-slideout-and-flag-brightness.md).
- **Red/Blue forced models** — F5 → Force Models exposes separate Model pickers under Red team and Blue team. With Red / Blue style selected, each team's chosen model keeps its fixed team colour. Selecting `(none)` retains the Team-then-Enemy model fallback; enable Tint skin to keep players' own models instead. Save applies the choices live; this menu change needs only a client DLL update.

- **9-anchor grid** (TopLeft / TopCenter / TopRight / CenterLeft / Center / CenterRight / BottomLeft / BottomCenter / BottomRight) plus per-element offset, scale, opacity, color overrides.
- **In-viewport repositioning** — `nchud_drag` preview overlay lets you see element bounds in-place rather than picking through text fields blind.
- **Per-element font picker + FontSz slider** — Tier A (engine built-ins: Tiny / Small / Medium / Large / Huge / Number / Chat) and Tier B (lazy-loaded UT4 fonts: Exo2 Bold, Lato, Ambex, Positec, Extreme) on every text-rendering alias. `FontSz` is a separate multiplier (0.5–2.0 slider, 0.25–4.0 hard cap) so you can dial in apparent text size at 4K without re-importing the UFont at a different `LegacyFontSize`. Lives on scorebar / score_kda today; portraits get it for HP/Armor numbers + respawn timers; the CTF banners get it too.
- **Five HP/Armor visual styles** (MinimalTypography / SegmentedBars / RadialArcs / HexChevrons / VerticalPills), per-element via the `style` extra. The font picker on `hp_armor` covers both the numbers and the HEALTH / ARMOR labels.
- **Custom split WeaponBar** — left/right columns with per-weapon picker (decide which weapons live in which column; remaining weapons hide entirely).
- **CTF flag-status indicators and banners** — flag silhouettes, world indicators, and both flag-status banners are enabled in the Stock preset and after resetting their rows. Each still appears only when its game-state conditions apply; the crosshair grab flash remains opt-in. Existing saved Hide choices are honored; uncheck Hide in the CTF section and Save to update an existing layout. Legacy alias `ctf_carrier_indicator` is shown as "CTF World Indicators" and its Hide box controls both the carrier and missing-base icons (scale/offset/opacity remain carrier-only). `ctf_you_have_flag`, `ctf_enemy_has_flag`, and `ctf_flag_status` remain independent draw-call aliases.
- **Beta tactical ribbon** — opt-in fourth team-display style for Wipeout and ElimPlus, with connected portrait cards and a compact score/clock core. It is stored as `[NetcodePlus] BetaTopBar`; disabling it restores the previously selected portrait, stock-roster, or Absolute Elim layout.
- **Optional opt-in overlays** (default OFF; appear in the editor with the Hide box pre-checked):
  - `damage_flash` — full-screen tint when you take damage. Tunable color, intensity (via opacity), and `flash_duration` (default 0.30s, linear fade).
  - `server_info` — small server-name plate (font/size/color/opacity). Reads `GameState->ServerName`, falls through to `ServerDescription`, then a string literal. Supports an explicit `name_override` Extras key for hub setups where `ServerName` is overwritten with the ruleset/match label.
  - `crosshair_flag_grab` — bring back the engine's grab flash if you want it.
  - `speedometer`, `minimap`, `accuracy`, `heal_ability` — pre-existing opt-ins.
- **HOST badge on scoreboards** — on host-controlled servers, a gold "HOST" tag identifies the player who can press Enter to start the match. It is warmup-only and is suppressed entirely when player ready-up is enabled, because no individual player controls the start.
- **Live preview** — every edit applies to the active HUD without a restart. Reset-per-row and Reset-All snap back to engine defaults snapshotted at startup.
- **JSON share via clipboard** — Copy / Paste buttons in the editor footer serialize the layout to/from the system clipboard. Validation + confirm dialog on paste. Same payload as `Saved/NetcodePlus/HUDLayout.json`.
- **Preset gallery** — 3 curated presets (Streamer Friendly / Comp Minimal / Quake Live Throwback) plus user save/delete, with procedural Slate thumbnails. First-run seeds Streamer Friendly so new installs get a polished baseline instead of stock UT defaults.
- **Multi-mode** — single layout file applies across all NetcodePlus modes (ElimPlus / Wipeout / NCPlusCTF / ShockDom / NCLeagueDuel / NCShaftArena).
- **Movable engine widgets** too — the alias table covers stock crosshair, killfeed, spectator score, announcements, voice-chat status, etc. Position overrides write straight to the widget's `ScreenPosition` / `Position` / `Origin` fields. A relocated killfeed now holds its spot mid-match (the engine re-anchors it every frame; NetcodePlus suppresses that stomp while a custom position is set).
- **FSE-safe color picker** — opens via a snapshot-and-restore window-mode swap (Fullscreen → WindowedFullscreen → restore on close) so the OS doesn't minimize the game and trap the picker in a bounce loop.

Open the editor in-game with the `nchud` console command. Layout persists to `Saved/NetcodePlus/HUDLayout.json`.

### Mutators

- **ClientHitsounds** — native damage hitsounds (`?mutator=ClientHitsounds`), the optional replacement for the `dcHitsounds` blueprint. 10 built-in presets with damage-pitched playback, client-side prediction so the sound lands at fire time instead of a round-trip later, and real pellet coalescing (a flak spread is one sound, not nine). Players can add their own by shipping a `UHitsoundPack` data asset (DisplayName + Low/Med/High) in a pak — discovered automatically, custom wins a name clash, and it needs no server support since hitsounds are resolved entirely client-side. Configured at **F5 → Hitsounds**. Shares the `Hitsounds` mutator group with `dcHitsounds`, so run one or the other.
- **ElimPlusMutator** — adds the ElimPlus-specific behaviors (rating/replicator hookup, BP CheckRelevance for placed-pickup filtering). Required when running `ElimPlus` game mode.
- **AWarmupRoamMutator** — auto-added by NCPlusCTF (incl. iCTF). Powers the `mutate warmup` console command: warmup-only invuln + firing-disable so players can learn the map. Stripped from everyone at match start via `NotifyMatchStateChange`; can never carry into live play.

### Utilities

- **Explicit client shot height** — NCP's fixed fire requests now encode the client's actual eye height relative to its pawn even when it matches the normal standing height. The existing 328 byte remains quantized to one unit and represents -126 through 128 units when explicit; zero remains a fallback for missing/invalid view data. Retries reuse the height captured for the original request. This avoids relying on the server's baseline eye height when the client omits an offset, and retains landing/crouch camera offsets through the existing decoder. It does not transmit the pawn's world position or add rewind. No server update or RPC change is required. `ncp.AlwaysSendFireZ 0` restores the previous omission within one unit of `BaseEyeHeight`.

- **Movement flush before precision fire** — on a local NCP pawn, a Shock/Instagib/Sniper hitscan shot submits any still-current, unsent movement from the same frame before its initial fire request. Normal shots already flush through UT's shot prediction; this covers eligible timer/buffered dispatches that would otherwise leave movement in the 11–25 ms batch. It uses the existing shot flag and saved rotation without changing timestamps, simulating another move, or adding target rewind. Stale/corrected/teleported frames and already-sent moves are skipped. This is compatible with existing 328 servers; it does not guarantee network arrival order or repair delayed/lost fire packets. `ncp.FireDebug 1` logs successful flushes as `[NCFireMoveFlush]`.

- **View/weapon bob settings consistency** — the local controller follows the finite `EyeOffsetGlobalScaling` and `WeaponBobGlobalScaling` values in Game.ini's `[/Script/UnrealTournament.UTPlayerController]` section, correcting profile overrides during play. Zero stays off and fractional values are preserved, including on Blueprint-derived controllers. The existing client ticker reconciles cached configuration about four times per second after profile application or travel; this is not a guarantee before the first frame/shot. Missing keys keep the stock behavior. This repair never edits or saves the profile automatically. The stock dialog and its persistence remain unchanged, including the separate Blueprint-controller stale-default/key-elision quirk. No server update or protocol change is required for this fix.

- **`weaponskins` console command** — opens Slate UI for per-weapon hide/show, skin selection, hitscan choice (Sniper / LG), **beam colors** (Sniper/LG via `LGColor`, Shock via `ShockBeam` — FSE-safe color picker, format matches the BP defaults' `Convert String to Linear Color` parser so the weapon BPs read the new color at spawn without parser changes), and **hidden-weapon beam origin** (`Back` / `Down` spinners — the tracer/beam spawn point relative to the camera when the weapon is hidden; defaults 10 / 35 reproduce stomach-height; try 10 / 20 for chest or 10 / 60 for hip-fire feel).
- **`weaponhand [right|left|center|hidden]`** — direct console command (writes to ProfileSettings).
- **`ready` / `ncpready` console commands (Hotfix 10)** — exactly the F5 → Ready action, bindable. `ready` yields gracefully if another plugin already owns that name; `ncpready` always works.
- **Network-visible weapon skins (new in 328)** — skins picked at F5 are no longer local-only cosmetics: the choice is validated server-side against a **fixed manifest of approved skins**, replicated, and rendered for everyone — other players, spectators (including joining spectate mid-match), on respawn/re-equip, and on dropped weapons, which keep the skin they were dropped with. Entitlement-checked and rate-limited, with a dedicated-server visual short-circuit so servers do no rendering work. Weapons whose skin doesn't live on material slot 0 (Flak, and the Lightning Gun — which is asymmetric, slot 0 in first person and slot 1 in third) are handled per-family rather than assuming slot 0.
- **Plugin-version check — retired (November 2026).** Servers no longer run the version handshake and never disconnect a player over their plugin version; it was only needed while servers moved from 328 to 329. A player with a missing or out-of-date plugin now gets no message from the server, and the hub no longer whispers an install reminder. The launcher keeps players on the current build. Clients still report their version when they join, so that a 329 server which has not updated yet does not kick them.
- **Concede vote ("gg vote")** — the losing team can end a lost match instead of playing it out. Any player types **`gg`** (or presses **F1** to confirm / **F4** to cancel) and the vote passes at **>50% of that team's humans**; the leading team is notified that a vote is brewing rather than being surprised by a sudden end. Server-authoritative, bots excluded from the count.
- **Announcer packs** — optional replacement announcer voice sets, plus a "legacy immediacy" option that restores the snappier old announcement timing. Selected per player (F5); persisted as `[NetcodePlus] AnnouncerPack` in Mod.ini. Client-side only.
- **Custom siphon powerup** — life-steal pickup spawning at sniper location with 90s timer.
- **Hit-plot replicator** — server analyzes hit positions for ServerShield-style debug visualization.
- **Stats integration** — replicates per-player accuracy + damage + armor counts via mode-specific `AInfo` replicators (`ANCLeagueDuelStatsReplicator`, `ANCShaftArenaStatsReplicator`, `AElimPlusStatsReplicator`, `ACTFStatsReplicator`, `AWipeoutDamageReplicator`, `AShockDomReplicator`) so dedicated-server clients can read stats that are server-only on `AUTPlayerState`.
- **Local + global ELO** — every rated mode (Duel, Shaft, ElimPlus) writes per-player Glicko-2 ratings to the hub's local `Saved/Mods.db` SQLite. On match end, hubs also push results to ut4stats.com (via StatSQL's HTTP layer) for a cross-hub global ELO leaderboard.
- **Anti-timing armor delay** (duel scoreboard) — armor pickup counts on the scoreboard hold for 4 seconds before incrementing, so opponents / spectators / streamers can't time pickups by watching the column. Per-armor-type timer; decreases (match reset) update instantly.

## Installation

1. Place the `NetcodePlus/` folder in `<UT4Install>/UnrealTournament/Plugins/NetcodePlus/`
2. Verify the directory contains `NetcodePlus.uplugin`, `Source/`, and `Binaries/`
3. Launch UT4 — the plugin loads automatically

For server admins: ensure `Binaries/Linux/` and `Binaries/Win64/` are committed if running dedicated servers across platforms.

## Configuration

### Console Variables

A player-facing subset is below; the **full server-side cvar / Mod.ini / URL reference lives in
[SERVER-ADMINS.md](SERVER-ADMINS.md)**. Every NetcodePlus cvar is `ut.*` or `ncp.*`, and none are
cheat-gated.

| CVar | Default | Description |
|------|---------|-------------|
| `ut.ProjectileTickRate` | 240 | Client-side projectile sim rate (Hz). Snapped to multiples of 60, clamped 120-720. Server always ticks 120. |
| `ut.EnableProjectilePrediction` | 1 | Visual prediction for non-hitscan weapons. Set 0 for raw server positions. |
| `ncp.CrossModeRetry` | 1 | Re-fire a held primary that landed mid-cycle after a shock ball / mode switch. 0 = legacy drop (kill-switch). |
| `ncp.ShockDriftCorrect` | 1 | Shock-ball per-tick heading re-assert (the high-FPS drift fix). 0 = stock-like. |
| `ncp.WarmupSpawns` | 1 | Warmup-only spawn-point learning markers (CTF / iCTF). |
| `ncp.UnclaimedRenderGate` | 1 | Server-side. Reject hits the shooter's client never claimed (the "gifted shots" fix). Leave on; widen `ncp.UnclaimedRenderSlack` (default 20) instead of disabling. |
| `ncp.SlideGraceMs` | 250 | Server-side. Grace window after a slide starts where validation accepts the standing capsule, covering the replication + anim-blend delay on the shooter's screen. 0 = pre-328 behaviour. |
| `ncp.HitscanSlideSearchExtraMs` | 15 | Server-side. One extra hitscan time-search rung (ms, clamped 0-15, zero padding) granted only when server posture history proves the target was mid-slide at that epoch. 0 = standard ±45ms search only. |
| `ncp.FrameShot` | 1 | Server-side. Click-frame shots for the instagib rifle, sniper rifle and Shock primary (December 2026). 0 = every shot is aimed the previous way. |
| `ncp.FrameShock` | 1 | Server-side. Include regular Shock primary in click-frame shots. 0 = regular Shock primary uses the previous firing. |
| `ncp.OrderPolicy` | 5 | Server-side. Order check on those weapons' hits against walls and nearer players at the shooter's full round-trip time. 0 = no player-order check. |
| `ncp.LiftRewind` | 1 | Server. Retry a rejected hitscan claim once for a rider on a rising vertical lift, a missing newer move on the deck, or the start of an upward lift jump. Uses measured server positions, including strafing. Requires a direct capsule hit above the deck at shot time and clear sight past other cover and players. Set 0 to disable this retry. The separate fix for missing movement samples stays active. |
| `ncp.LiftSmoothing` | 1 | Client. Smooth small vertical corrections to remote riders over up to 25 ms after the first frame. Collision updates immediately. Set 0 for stock UT smoothing. |
| `ncp.LiftSync` | 1 | Client. Retry a missed vertical Generic Lift stop and recover when a stationary remote player overhangs the ledge. Set 0 to disable both retries. |
| `ncp.FrameFastMoves` | 1 | Client. Send ground movement about every 8 ms while holding a click-frame weapon at a net rate of 72000 or more. 0 = previous 25 ms batching. |
| `ncp.ProjectileOriginRewind` | 0 | Server-side, experimental. Spawn projectiles from the shooter's rewound historical position instead of the stock origin. 0 = stock origin (default, recommended). |
| `ncp.FireProvenance` | 0 | Server-side diagnostics for the Hotfix 12 firing-authority gate: logs the `[NCFireAuth]` decision trail (SYNC / ACCEPT / BLOCK / SHOT / SPAWN / STOP). 0 = off (default); high volume when on. |
| `ncp.ShotOriginDebug` | 0 | Server. Log precision-shot origins and the stock delayed movement marker with event/route, age, position and fallback details. Logging only, compatible with 328 clients. See [shot-origin diagnostics](SHOT-ORIGIN-DIAGNOSTICS.md). |
| `ncp.FlushMoveBeforePrecisionFire` | 1 | Client. Submit a fresh queued move before Shock/Instagib/Sniper hitscan fire on NCP pawns, using existing 328 movement messages. 0 disables the extra flush; no effect on server rewind or projectile modes. |
| `ncp.AlwaysSendFireZ` | 1 | Client. Always send explicit eye height in the existing fixed-fire Z byte, including at normal standing height. 0 restores legacy omission near `BaseEyeHeight`. Compatible with existing 328 servers. |
| `ncp.RemoteAnimationURO` | 0 | Client, experimental. Above 240 fps, distant peripheral player bodies may animate every other frame (never the viewed, aimed-at or nearby ones). Requires `a.URO.Enable 1`. 0 = authored settings (default). |
| `ncp.KillcamAudioGuard` | 1 | Client. Pause looping audio owned by the *hidden* killcam world (the phantom weapon/ambient loop fix). 0 = stock behavior. |
| `ncp.FriendlyTargetProbeHz` | 240 | Client. Rate cap on the crosshair friendly/name trace (stock traced every rendered frame). Camera cuts / view-target changes / big pose jumps refresh instantly. 0 = stock every-frame probing; range 30-1000. |
| `ncp.HighPollingMouseCoalesce` | 0 | Client, opt-in (launcher → *Experimental: batch high-polling mouse input*). Sums captured gameplay mouse motion and delivers it once per rendered frame with identical integer deltas + sample count, skipping Slate's per-packet UI routing. A wash at 1 kHz; a real game-thread saving at 4-8 kHz. Menus/editor/cursor/focus-loss keep stock behavior. |

> ⚠️ **Don't enable `ncp.GhostFix`.** It's a parked experiment (0 by default) — the current version breaks
> consecutive held weapon switches. A pawn-level v2 is pending; leave it at `0`.

### Mod.ini

Lives at `<Saved>/Config/Mod.ini`. Most plugin-side knobs go here; some are per-player (client `Saved/`), some are per-server (server `Saved/`), some apply to both — noted per section.

**`[NetcodePlus]`** (server-side):
- `bUsePlayerReadyUp=False` — opt in to UTComp-style F5 Ready/Not Ready instead of host-controlled start. All active human players must be ready; spectators and bots are excluded. The final countdown locks readiness, so it cannot be cancelled by unreadying or roster changes after it begins unless every active human leaves.
- `VersionReportTimeoutSec` — no longer does anything. It was the grace window of the plugin-version check, which was retired in November 2026 (see the note above). The line can be removed.
- ElimPlus also reads `[NetcodePlus]` on the server for anti-camp (`ElimEnableAntiCamp` / `ElimCampThreshold` / `ElimCampCheckInterval` / `ElimCampWarnCooldown`), uneven-team health scaling, and the 6-0 mid-game shuffle. Full list with defaults in [SERVER-ADMINS.md](SERVER-ADMINS.md) §5.

**`[NetcodePlus.WeaponSettings]`** (per-player):
- `Hide.<WeaponClassName>=1|0` — hide/show first-person mesh per weapon.
- `HiddenBeamBack=10.0` — when a weapon is hidden, how far behind the camera the tracer/beam spawns (units). Clamped 0–100.
- `HiddenBeamDown=35.0` — how far below the camera. Defaults 10 / 35 = stomach height; 10 / 20 = chest; 10 / 60 = hip-fire.
- `Skin.<WeaponSkinTag>=<AssetPath>` — applied skin per weapon family. **Enabled in 328** (previously gated off). Chosen at F5 → Weapon Skins; the selection is validated server-side against a fixed manifest of approved skins, replicated, and visible to other players and spectators — including on dropped/picked-up weapons.

**`[WeaponSkinsPlus]`** (per-player):
- `HitscanChoice=Sniper|LG` — hitscan weapon preference (Sniper Rifle vs Lightning Gun). Set via the `weaponskins` menu toggle.
- `LGColor=(R=...,G=...,B=...,A=...)` — beam color for both Sniper and LG. Format is `FLinearColor::ToString` output; read by the BP `Convert String to Linear Color` node in `UTNPLightningGun` / `UTNPSniper` defaults.
- `ShockBeam=(R=...,G=...,B=...,A=...)` — beam color for the Shock primary. Same format; read by `UTNPShockRifle`.

**`[UTPUGS_STATS]`** (server-side — CTF perf + respawn tuning):
- `CTFRespawnWait=1.5` — regulation respawn for normal-sized ordinary weapon CTF matches (`MaxPlayers > CTFSmallGameMaxPlayers`). Fractional values honored. saCTF and iCTF ignore this and `CTFRespawnWaitSmall`: they use a fixed 1.0s.
- `CTFRespawnWaitSmall=1.0` — respawn for small games (1v1 / w00t).
- `CTFSmallGameMaxPlayers=2` — `MaxPlayers <= this` uses `CTFRespawnWaitSmall`. Raise to 4 if you want 2v2 to also get the fast respawn.
- `AutoPauseOnDrop=True` — bot-PUG auto-pause. **Hotfix 10:** hard drops are now detected by connection silence in seconds (not the engine's ~60s timeout), and coverage extends through the locked F5 ready countdown; a returning player must rejoin their team slot before the match resumes.
- `PauseDropDetectSeconds=4.0` — seconds of connection silence before the pause-immune watcher freezes the match (clamped 1-30).
- Other knobs in this section tune the live CTF perf scoring used for ELO + the live Glicko system; see `LoadCTFPerfConfig` in `NCPlusCTFGameMode.cpp` for the full list.

**`[UTPUGS_SPAWN]`** (server-side — CTF spawn picker tuning): per-knob list in `LoadSpawnConfig` (penalties for flag-carrier proximity, enemy LOS, freshness window, etc.).

### URL Flags (server command line)

Standard UT4 URL flags that NetcodePlus modes honor:

- `?BalanceTeams=true|false` — enables / disables the auto-balancer in ElimPlus (gates both `PickBalancedTeam` override and the pre-match `RebalanceTeamsForMatchStart`). Default true.

### ElimPlus testing knobs (`Game.ini` or BP defaults)

```ini
[/Script/NetcodePlus.AElimPlusGame]
bRandomizeBotElo=true     ; default true — give each bot a random ELO in [BotEloMin, BotEloMax]
BotEloMin=1400
BotEloMax=1600
MinimumEnemySpawnDistance=3600.0
```

Mods.db schema for ELO data (server-only, gated by `USE_SQLITE = UE_SERVER`). One table per rated mode; all live in `Saved/Mods.db`:

```sql
-- ElimPlus (team-based Glicko-2 + per-round PPR)
SELECT UniqueId, Rating, RD, Sigma, TotalPoints, RoundsPlayed,
       (TotalPoints / NULLIF(RoundsPlayed, 0)) AS LifetimePPR
FROM NCRatingElimPlus;

-- NCLeagueDuel (1v1 Glicko-2)
SELECT UniqueId, Rating, RD, Sigma, GamesPlayed, Wins, Losses, Draws
FROM NCRatingDuel;

-- NCShaftArena (1v1 Glicko-2, beam-only)
SELECT UniqueId, Rating, RD, Sigma, GamesPlayed, Wins, Losses, Draws
FROM NCRatingShaftArena;
```

Hubs use these tables as the local source of truth. A parallel push to ut4stats.com (via StatSQL) feeds a cross-hub global ELO leaderboard so a player's rating accumulates across all participating hubs.

### Lag Compensation Tunables (BP-editable on weapon classes)

| Property | Default | Purpose |
|----------|---------|---------|
| `MaxRewindMs` | 250 | Max one-way rewind cap |
| `FudgeFactorMs` | 20 | Legacy projectile catch-up / delayed-fake jitter buffer; server hitscan uses `ncp.HitscanFudgeMs` |
| `ProjectilePredictionCapMs` | 120 | Max projectile fast-forward |
| `HitScanPadding` | legacy | Server hitscan moving-primary and fallback padding use `ncp.HitscanPrimaryPadding` / `ncp.HitscanSearchPadding` |
| `HitScanPaddingStationary` | 10 | Capsule padding for claimed stationary targets |
| `bEnableProjectileRewind` | (BP per-weapon) | Master toggle for projectile hit-claim validation |
| `ProjectileRewindMaxScale` | 1.0 | Full half-RTT rewind at low ping |
| `ProjectileRewindFullPingMs` | 100 | Below this ping, full rewind applied |
| `ProjectileRewindMaxPingMs` | 150 | Above this ping, no rewind (cliff) |
| `ProjectileRewindMinScale` | 0.5 | Rewind scale at the upper boundary |

## Building from source

NetcodePlus is a C++ plugin. To rebuild:

1. Have UT4's editor build set up (Visual Studio 2022 — VS2017 also works — plus the Linux toolchain for server builds)
2. Right-click `UnrealTournament.uproject` → Generate Visual Studio project files
3. Build `UnrealTournamentEditor` from VS for development, `UnrealTournament` for shipping
4. For dedicated server: build `UnrealTournamentServer-Linux-Shipping` or `-Win64-Shipping`

Plugin code is under `Source/Public/` (headers) and `Source/Private/` (impl). Module name is `NetcodePlus`.

## Development notes

- **UE4 4.15 quirks**: no `FString::TrimStartAndEnd()` (use `.Trim()`), `ServerMutate()` is on `AUTPlayerController` not `APlayerController`, PCH mode is `UseExplicitOrSharedPCHs` so `.cpp` files must include `UnrealTournament.h` (or `NetcodePlus.h`) before UT headers. Same rule applies to plugin **headers** that include UT engine types — `#include "NetcodePlus.h"` must be the first include or unity-bundle reshuffles trigger UDataAsset / ULocalMessage cascade errors.
- **Class layout / ABI**: never subclass `AUTGameState` in plugin C++ (engine class layout mismatch crashes on level load). Use a separate replicated `AInfo` actor for game-mode state.
- **FlagBases access**: never directly access `CTFGameState->FlagBases` — use `GetFlagBase(idx)` accessor (vtable-dispatched, ABI-safe).
- **Vendored libraries**: hide non-UE4 C++ libs (e.g. Tron's TeamGlicko-2) behind a Pimpl in your wrapper header. Strip any `<iostream>` / `<fstream>` / stdio includes from vendored sources — they pull `<Windows.h>` on MSVC and poison the unity-build PCH chain. `FElimPlusRatingSystem` is the canonical example.

## Related projects

- **ClientDemos** — Client-side demo recording (UT99/UTComp-style) — separate plugin repo at github.com/jmortley/ClientDemos
- **StatSQL** — Database integration for match stats — separate plugin

## License

NetcodePlus's original source is licensed under the [Apache License 2.0](LICENSE). It
builds against Epic Games' UT4 / Unreal Engine 4 code, which is governed by the
[Unreal Engine EULA](https://www.unrealengine.com/eula) and is **not** covered by this
license. Third-party components (the vendored Glicko-2 library) retain their own
copyright — see [NOTICE](NOTICE). See [CONTRIBUTING.md](CONTRIBUTING.md) to get involved.

## Credits

- Maintained by [phantaci](https://github.com/jmortley)
- Built on top of Epic Games' UT4 codebase
- Team Glicko-2 rating library by [Tron (tronunator)](https://github.com/tronunator/Glicko2), used with permission
- Design influenced by UTComp's NewNet projectile sync and lag-comp patterns
- Click-frame shooting is based on [InstaGibPlus](https://github.com/rxut/InstaGibPlus)'s next-netcode work for UT99

## Branch policy

- `main` — stable releases
- `dev` — active work; merged to `main` at release boundaries
