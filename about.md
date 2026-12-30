# Genie

**Beta.** The Pathfinder beats main levels, Dash and its sideways parts included, The Tower, and many extreme demons, moving objects included, like Tidal Wave, Bloodlust, GRIEF and Carmine Bullet. The hardest ones take minutes and a lot of memory. Ganja Wizard and most of the big platformer levels are still too much for it.

A macro bot for SLL and ILL levels. Open the menu with **F8** or the button in the pause menu.

- **Bot**: record, play, save and load macros (.gdr2, .gdr or .gdr.json, Mega Hack and other bots can open them too), new files in the folder show up at once and you can drop them onto the game, record P1 and P2 separately, exact practice-mode checkpoints
- **Pathfinder**: finds out which TPS the level needs, records it once, finds a route in a fast simulation on all CPU cores, plays it on the real game engine, writes the macro and checks it from 0%. The camera follows the highest percentage. **Look** changes the colors and effects
- **Shorten**: removes inputs that change nothing, from its routes or from any loaded macro
- **Render**: plays a macro into an MP4 with game sound, needs ffmpeg.exe
- **Physics**: any TPS up to 1,000,000, auto TPS, 2.1 physics like in the real 2.1
- **Hacks**: speed, frame stepper (F9/F10), noclip, trajectory, hitboxes, autoclicker, status labels
- **Editor**: change, add or delete single inputs
- **Settings**: themes, your own colors, fireworks, snow and rain
- **Path in the editor**: the level editor shows where the loaded macro flies, both players, with every click

How the game computes slopes, orbs and other details was learned with the help of the [Auto Pathing Tool](https://github.com/aliakigreque/APT) by aliaky. Genie's code is its own.

Attempts that use any of this never save progress, stats or rewards.
