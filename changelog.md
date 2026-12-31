# v0.1.0-beta-new-years

Happy New Year!

- **Geometry Dash 2.2091**: works in it now, with a file of its own. 2.2081 still works too
- New logo
- **Platformer levels**: the Pathfinder explores them on its own, finds keys, waits for lifts and slow doors and takes teleports. It beats The Tower in about a minute. The other official ones are still too much for it
- **2.1 physics are 1:1**: compared with a real 2.1 tick by tick, also in the Pathfinder, which could not use them before
- **New look** for New Year, with fireworks, snow or rain, and a "Settings" page to pick another theme or your own colors
- **Macros show up at once**: put a file into the macros folder, or drop a .gdr2, .gdr or .gdr.json onto the game, and it is in the list without a restart
- **Keys, coins and counters**: the Pathfinder collects what a level asks for before it lets you through, also over several triggers, with delays, countdowns and simple item math
- **Doors and floors that a click moves**: it knows when they start, how they ease and when they are done, instead of flying there and correcting itself
- **More kinds of tight gaps**: between saws, turned spikes and things that move, and where the gameplay is sideways
- **Triggers it missed**: when what killed it would have moved away after another trigger, it goes for those, and leaves the ones that make it worse. Like the blocks in Dash that push the spiked ceiling up, or down
- Decoy orbs that only switch on a spike no longer count as something it has to click, and flying past the end without finishing counts as a death
- Several teleports in the same tick, and walls that go or come right when you get there, work like in the game
- The path preview no longer sets off triggers behind orbs, that could open or close things too early in playback
- **Sideways gameplay**: the Pathfinder knows what happens when a trigger rotates the gameplay, and finds its way up, down and back again. It beats Dash in about 4 minutes
- Checked against the real game in 1900 rooms, every kind of orb, pad, portal, block and many triggers with all gamemodes. That fixed spiders that jump right before a block begins, upside down ufos that fly into breakable blocks, objects that a scale trigger makes bigger, and force circles that push less the further away you are
- **Collects every orb a level asks for**: when something right in front of the end only opens after enough clicks, it plans for that from the start. That is how it beat Carmine Bullet once, in about 15 minutes. Other runs of it get stuck
- A ball that falls out of the level no longer counts as the furthest it got
- When one of two players is stuck in a dead lane, it finds out which one, and only closes that lane
- **Finds the TPS faster**: at a wall it only asks whether 960 is enough, solves the level with that and then looks for the lowest rate for all of it. It used to measure every wall and start over each time
- Stops and says why when the player does not fit through a gap, instead of trying higher and higher rates
- **Tight slope tunnels in single player**: a wave follows them tick by tick, like it already did in levels for two. And it knows that slopes pull a wave in from one unit away
- **Fewer useless clicks**: a finished plan loses the clicks it does not need, on both players, and steering above 1000 TPS no longer clicks when that changes nothing
- **Ships and swings steer with green orbs** in two player levels above 1000 TPS. The first click on one throws them the wrong way, so it never tried a second one
- Playing a macro that clicks orbs thousands of times a second no longer freezes the game
- **Tries other routes**: when it is stuck at a wall, it goes back to where another way split off and takes that one, also when it is harder
- **Clicks as often as it needs to in one frame**: orbs stacked on each other and the jump after them were impossible for it, it stopped after two clicks
- The popup at the end just says how many seconds it took, the details are in the Pathfinder tab
- Fixed the gravity in duals of a wave and a cube: the game links them like two of the same kind, the simulation did not
- Finds out which TPS a level needs before it starts flying: the one named in the description, or it tries the level in its simulation, and when there is no way through it measures the lowest rate that fits a click into that gap
- **No TPS cap** for the Pathfinder: at tiny gaps it goes as high as it has to, up to the game's own 1,000,000. It aims at the middle of the gap with every tick there is
- **Extreme two player levels**: it steers cubes in tunnels lower than they are, and ufos through stacks of up to seven black orbs, up to eight clicks in one tick. Each player is steered on its own, also when the other one is about to die
- **Hovers in tiny gaps with any gamemode**: a ufo that has to spam a black orb between two blocks, or a cube that spams a blue one between spikes. It aims at the middle there, measures the TPS for it, and lets go and clicks again in the same tick when it was already holding
- **Two player levels with tiny gaps**: above 1000 TPS it solves each player in their own lane, keeps aiming at one gap instead of swinging between two, and then flies both together. In misery (with 4 objects and one trigger fixed) it gets to 95%, after several minutes of planning
- Playing such a macro is many times faster, every orb left invisible effects behind that the game went through on every tick
- Macros with millions of clicks can be saved and loaded as .gdr without filling up the memory
- It shows how far the plan is instead of sitting at 0.00%, and plans at full speed when you click into another window
- Remembers every pad and orb that was used, also where levels stack hundreds of them on one spot. It used to forget all but the last 20 and then planned with pads that no longer work
- Sees when a gap is too tight for the current TPS and measures the rate it needs right away, instead of trying the same spot again and again first. Shows "Finding the TPS" while it does
- Stuck in front of a tiny gap it dives straight for the gap behind the wall, from many points: a ufo that had to drop into one in time never found the moment
- **Two player levels where the two take different portals**: when the first player flies past a gamemode portal, the second one is sent there. In misery that is the ufo on top and the wave below
- When the second player changes the speed of both, the first one gets a new way from there on
- Looks for pads and portals that turn the gravity long before a wall: upside down there can be a way on where there was none
- A small spider jumps in the right tick at a very high TPS. Standing only counts as that in every few ticks there, the simulation did not know
- Orbs that start to follow the player no longer disappear in the simulation for a moment. That ended runs in the last tunnel of misery
- **Zigzag tunnels**: it sees the room between slopes and steers small waves through the middle of it, above 1000 TPS
- Knows triggers that open something when they are touched, so in levels for two each player can open the lane of the other one
- When the second player appears at a dual portal in a spot where it always dies, the first one goes through that portal another way
- Saves macros as .gdr2, which Mega Hack opens directly: put the file into the replays folder next to GeometryDash.exe. .gdr and .gdr.json are still there, Mega Hack has to convert those
- Macros are not one tick early in Mega Hack and xdBot anymore, and theirs not one tick late in Genie. Your old ones still work here
- A macro with millions of clicks is a few MB now instead of over 100
- New switch in the Pathfinder tab: **Any route if stuck**. In 2 player levels it goes for the intended route first, and takes any that works when that gets nowhere for 2 minutes. Off = only the intended one
- The Pathfinder finds the best TPS of 2 player levels right after its first look, from all their gaps. When it is stuck it tries 960, 1920, 3840 and so on until one works, and then looks for the lowest one that still does
- Above 1000 TPS a wave or a dash doesnt fly over the whole level anymore when it can slip out of the tip of a zigzag
- Knows on which tick a trigger takes an orb, pad or portal away, and stays lined up with the level above 1000 TPS. It could be 2 units off, that is 25 ticks at 6000 TPS
- When it raises the TPS it keeps the way it already found
- The smooth camera shows both players in duals, each with an icon and a line of its own
- The mod 8ro's Editor Utils can send you from the editor straight into a Pathfinder run

# v0.1.0-alpha

- Auto Bot is called **Pathfinder** now
- Gets much further in levels like Carmine Bullet, though it does not beat that one yet: one flight shows it the whole level, because orbs and teleports that turn it around no longer end that flight, and it hits speed portals on the same tick as a real run
- After a mistake it goes on from the plan it had, also when that plan was not finished, and checks long plans in the game earlier
- Keeps enough ways open that can still open a gate far ahead
- **Path in the editor**: the level editor shows where the loaded macro flies, both players, with every click. It is saved with the macro. The menu opens in the editor too, from its pause menu
- Finds out which TPS a level needs before it starts flying: the one named in the description, or it tries the level in its simulation and goes up to 480 or 960 when there is no way through
- Fixed the bot still running after you left the level with the Edit button: the next level or the next run started broken
- Fixed a crash of the game itself, when a trigger or another mod sends an object to an impossible position
- Fixed: a solved macro was lost when you left while it was being shortened, the raised TPS stayed after quitting, and Play blocked the buttons in another level

# v0.1.7-dev-alpha

- The smooth camera no longer moves the invisible floor and ceiling in some ship parts. It made good routes fail for no visible reason
- It no longer keeps dying at the same spot forever because it took a plan that stops halfway for a finished one
- Knows secret orbs that switch off a spike further ahead, like in GRIEF, and takes them when there is no other way

# v0.1.6-dev-alpha

- Macros can be saved as .gdr too, not only .gdr.json, so other bots can open them. Click the format next to Save to switch. Both load back in, also the ones from other bots
- Huge levels like Carmine Bullet need less than half as much memory
- Long levels are solved much faster: after a small mistake it corrects that and goes on with the plan it had, instead of planning the whole rest again
- When it dies somewhere and does not know why, it stays away from that spot at once
- Up to three times faster in levels where many objects follow the player
- When a lane ends at a wall, it starts right behind the last hard part and closes the lane earlier and earlier

# v0.1.5-dev-alpha

- Levels where the two players are in different places: both are recorded and searched on their own, with their own buttons, and put together where something concerns both
- Objects that follow a player: at once, with a delay or only in height, for both players
- Follows teleports to anywhere in the level, players that turn around, teleport triggers and triggers that turn the controls off
- Clicks several times within one tick where that is the only way, like at the first dash orbs of Ganja Wizard, or for the lowest possible robot jump
- The search no longer loses rare ways: it keeps very different positions apart, also by fractions of a tick, goes back far enough to take another lane and repairs its last plan instead of starting over
- The simulation is more than twice as fast in levels full of moving objects
- Understands gates that only open after enough clicks on toggle orbs, and collects those orbs when there is no other way past
- Neither player leaves the level over the top any more, where the second one was missing later on
- Remembers earlier flights where the player went another way, as many as fit into half of the PC's memory
- Many details of the physics: orbs touched during a spider jump, dashes from turning orbs, slopes that lie on their side, size portals on slopes, the order in which orbs are touched, orbs that are switched off in the moment of the click
- When a lane ends at a wall, it looks for another one from the start, with that lane closed
- New icon

# v0.1.4-dev-alpha

- New engine for the auto bot: it records everything the level does in one flight, moving objects included, then looks for a route in its own copy of the game's physics, on all CPU cores
- That copy runs millions of ticks per second. Extreme demons that took minutes or never got done are now solved in seconds
- Much less luck: it compares thousands of ways side by side, prefers few clicks and only plays the finished route. Where the real game differs, it learns from that and goes on from there
- Triggers that work when they are touched: it finds out which ones to avoid and which ones to hit
- When the new engine gets nowhere, the search of v0.1.3-dev-alpha takes over
- Fixed the trajectory flipping the real player in dual mode, which could kill a macro in playback
- Fixed positions being slightly old in the middle of an update

# v0.1.3-dev-alpha

- Much smarter auto bot: it plans ahead with the trajectory simulation, compares many ways at once and only plays the ones that survive
- The planner goes through gamemode, gravity, size, speed, dual and teleport portals, and holds and lets go of dash orbs
- Places that keep failing are avoided, and the longer it is stuck, the further back and the more precisely it looks
- Jumps that only work on a single tick are tried on every tick
- Fixed the search misjudging where the player is after speed portals. The game draws the icon up to 5 blocks ahead of it for a moment
- When stuck it prefers places it has not been to, and goes back to where it could have had another size, gravity, gamemode or speed
- With auto TPS, it raises the TPS after about two minutes without progress instead of half an hour, and goes on with the best run
- Running along the empty ground under or over a level no longer counts as a way to beat it
- New look: a glowing rose gold ribbon for the best path, failed paths that fall apart into sparkles, a dash beam and rings around the next orbs, pads and portals
- No more death effects, trails, particles, flashes and screen shake while the auto bot searches
- The camera starts and stops gently, and the level keeps the colors of the furthest point
- "Look" button on the Auto Bot tab: color presets, own colors, thickness, glow, fade time, camera speed, sparkles and highlights

# v0.1.2-dev-alpha

- New menu in the game's own style, with a button in the pause menu
- Smooth camera: while the auto bot searches, the view glides to the highest percentage instead of jumping around
- "Auto Bot: %" label at the top of the screen
- Settings for the camera, the label, shortening, search memory, keys and folders
- Fixed macros that passed the check from 0% but died in playback. Landing on a block could move the player depending on frame rate and camera
- The auto bot no longer waits for V-Sync

# v0.1.1-dev-alpha

- Smarter auto bot: remembers the situations it has been in, goes back and tries other paths when it is stuck, and can choose to do nothing
- Nearly three times as many tries per second in Britney No Sclears
- Fewer inputs: merges several short clicks into one hold
- Auto TPS starts at 240 unless the level's description names a rate
- Flying outside of the level counts as a dead end
- Fixed a crash when the auto bot started in Fingerdash

# v0.1.0-dev-alpha

- First version
