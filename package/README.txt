Engine Fixes and Tweaks 1.5
for Vampire: The Masquerade - Bloodlines
==========================================

Fixes bugs in Bloodlines' engine and game code, makes startup and loading faster, and adds
optional tweaks for NPC movement and eyes. It changes no game data files (models, maps,
scripts or text), so it works alongside content mods.


REQUIREMENTS
------------
- Vampire: The Masquerade - Bloodlines with the Unofficial Patch (Basic or Plus).
- BLSE (Bloodlines Script Extender) 0.6.1 or newer.
- With Unofficial Patch 12.0 or newer: BLSE 0.6.3 or newer. With an older BLSE, the
  fixes for NPCs and eyes that live in vampire.dll stay off on these patch versions.
- The startup companion needs the game to run in windowed mode. In full screen it stays
  off and the game starts as usual.

Every part checks the game files and the exact code it changes before it touches anything.
Newer Unofficial Patch releases that edit the game's DLLs in place should keep the fixes,
tweaks and speedups working without an update. On a game build it does not recognize, where a
patch changed the code a fix needs, or if another mod already changed the same code, that
part stays off and Bin\loader\blse\blse.log says why. The rest of the game is not affected.


INSTALLING
----------
1. Install BLSE first.
2. Copy the Bin folder from this archive into your game folder (the folder that contains
   Vampire.exe), merging it with the existing Bin folder.
   This adds Bin\loader\blse\mods\engine_fixes, and Bin\loader\engine_fixes_intro.vtm with
   its settings file engine_fixes_intro.ini.
3. Start the game. Bin\loader\blse\blse.log lists each part as it switches on.

Uninstalling: delete the folder Bin\loader\blse\mods\engine_fixes and the files
Bin\loader\engine_fixes_intro.vtm, engine_fixes_intro.ini, engine_fixes_intro.log and
engine_fixes_intro.log.old.
Updating: copy the new Bin folder over the old one. This replaces the settings files, so
back them up first if you changed settings. Settings files from 1.0 still work, but they
have no [Startup] and [Loading] sections, so startup and loading stay at the game's speed.


SPEED
-----
- Faster startup: the game starts loading at once instead of after the logo videos, with a
  dark window instead of a grey or white one while it loads (the startup companion,
  engine_fixes_intro.vtm). The startup work itself is shorter too: the game's packs are
  indexed once, so its many file look-ups at startup no longer search every pack from
  start to end, and each sound folder is listed once instead of twice.
- Faster first load: the first save you load in a session builds the game's sound tables
  with the same pack index, about 2 seconds faster.
- Faster loads: every save load and area change looks up sounds, missing files and models
  faster, and the last part of a load (before you can play) is no longer held back by the
  game's frame limit.
Tip: the Unofficial Patch can also skip its "press Enter to continue" prompt after loads:
in Bin\loader\loader.ini, set "Loading Wait For Enter = 0" in the [Tweaks] section.


FIXES
-----
- Crash after an engine restart: the game could crash when the engine restarts (the
  console's _restart command, or changing some video settings) after you had played.
  Fixed.
- Discipline effects left floating: Presence's golden halo stays on a vampire after it
  dies and disintegrates, and attached effects can outlive the character they belong to.
  They are now removed with their owner.
- Eyes twitching the wrong way: whenever an NPC looks somewhere new, the game first moves
  its eyes in the opposite direction for one frame. Fixed.
- Idle fidgets cut off: NPC idle animations could be swapped out mid-animation, making the
  NPC flick into another pose and back. Fixed.
- Walk cycle restarts: an NPC that stops and starts walking in the same instant restarted
  its walk cycle, a visible hitch. Fixed.
- NPCs using the player's idle animations: some NPCs could play the player character's
  idles. Fixed.
- Leg direction snapping: the game ships with a debug setting on that snaps NPC legs to a
  new walking direction instead of blending. Turned off.
- Leg movement in steps: NPC leg movement updated only 10 times per second on screen
  while the rest of the body moved smoothly. It is now blended every frame.
- Uneven NPC animation: between the game's 10 updates a second, NPC animations could freeze
  or run ahead for a moment. They now keep moving evenly.
- NPC posture snapping: NPC posture transitions (standing, seated, low, lying) are now
  blended smoothly.
- Signs drifting off their doors: signs and other parts fixed to a turning door (such as the
  "Blood Bank" sign on the Santa Monica clinic) now move exactly with it.
- Water clip plane artifacts: fixed-function surfaces (such as the Santa Monica sewer canal
  floor) are no longer clipped by a double-transformed clip plane during water refraction.
- Environmental Effects audio echo: enabling Environmental Effects (dsp_on 1) no longer
  applies the broken master-bus wall-delay (dsp_spatial preset 40) or overflows MDY_Alloc
  with +INF, while keeping room reverb, underwater, Frenzy and speaker effects intact.
- Stiff upright feeding victims: feeding victims (especially patrolling/walking NPCs) no
  longer snap upright into standing idle mid-feed, and mismatched attacker/victim feeding
  animations stay in sync.
- Missing walls and props during feeding: nearby walls and props remain visible during
  feeding; only ceilings and geometry that actually block the feeding camera are hidden.
- Invisible player and victim during feeding: the player and victim no longer disappear
  when the feeding camera orbits into a wall or across an area portal.


PERFORMANCE
-----------
On by default in [Performance]; each can be switched off.
- SSE2 math, memory copy, string compare, timer and angle-matrix optimizations.
- Vtable-cached monitor camera casts, O(log N) console RichText line lookup, O(1) ConVar
  lookup cache, and faster delta-bit, property-codec and vstdlib helpers.
- Faster drawing: faces, bones, cables, shader constants and visibility checks use SSE2, and
  repeated rays against the level and memory checks are answered from memory. The picture
  stays the same.
- Shorter hitches when a character first appears: a model's missing materials are searched
  once instead of about ten times.
- Rain, fire and similar effects that are out of sight stand still instead of being
  calculated in every frame.


TWEAKS
------
On by default; each can be switched off.
- Smoother NPC steering: NPCs walking around each other or obstacles no longer zig-zag,
  flick into a sidestep or backpedal, or stall for a moment. Their steering is smoothed,
  and the game's own direction is used whenever the smoothed one would be blocked, close to
  a waypoint, or while an NPC is walking a scripted scene.
- Leg direction smoothing: limits how fast the legs' walking-direction blend can change.
- Relaxed eyes for Knox: Knox Gorman's eyes are opened very wide, so he seems to stare.
  His upper eyelids are relaxed; how much is adjustable.
- Calmer dialogue glances: in dialogue, NPCs glance away every few seconds. In the
  unmodified game the eyes sweep slowly up, down or sideways and back, which looks like
  an eye roll. The glances are reshaped: gentler, less frequent and mostly sideways. Speed,
  angle, timing and direction odds can all be adjusted, or glances switched off. Moods
  with hand-made glances (for example Apathy's bored eye roll) are left as made by default.


SETTINGS
--------
Bin\loader\blse\mods\engine_fixes\engine_fixes.ini, grouped into fixes, speed and tweaks.
Bin\loader\engine_fixes_intro.ini for the startup companion (for example, to keep the logo
videos). Every option is explained in the files. 1 = on, 0 = off.
Changes made in GiltUI's mod menu apply while you play, except the startup settings, which
need a restart of the game; loading settings apply from the next load. After editing a file
yourself, restart the game, or type ef_reload in the console for engine_fixes.ini.


REPORTING A PROBLEM
-------------------
Include Bin\loader\blse\blse.log from the session where it happened (and the crash log
next to it, if the game crashed). For startup problems, also include
Bin\loader\engine_fixes_intro.log.


LICENSE
-------
Engine Fixes and Tweaks is free software under the GNU GPL version 3, with an attribution
term and a permission to combine it with the game. See NOTICE.txt and LICENSE.txt in the
release archive.
Source code: https://github.com/bbnng/engine-fixes
