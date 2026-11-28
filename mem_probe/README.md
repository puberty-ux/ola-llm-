# mem_probe: step 1 of the in-game AI assistant

A small GoldHEN plugin that answers one question for each game you play:
**is there enough free GPU memory to run a small vision model while the game is running?**

It only reads the kernel's memory map. It allocates nothing, hooks nothing and never touches the game.

## What it does

- Every 2 seconds it measures free direct memory (the GPU's memory): the free total, the biggest free block, and the 4 biggest blocks together.
- It also watches every memory allocation and release the game makes, so short peaks between samples are still caught, and it counts any allocation the game itself failed.
- It appends a line to `/data/GoldHEN/mem_probe/<TITLEID>.log`.
- It keeps the session's **worst moment** in `/data/GoldHEN/mem_probe/<TITLEID>_summary.txt`, with a verdict:
  - `2B model fits`: at least ~1.5 GiB in one block (Qwen3.5-2B, smarter)
  - `0.8B model fits`: at least ~0.7 GiB in one block (Qwen3.5-0.8B)
  - `no model fits`: we'd need option 2 (the AI on your PC or phone over Wi-Fi)
- **Hold R1 + TOUCHPAD for 2 seconds** to see the numbers right away as a notification. It also writes a MARK line into the log, so you can tag moments like a big fight.
  (In Spider-Man the touchpad also opens the map. That's harmless; just close it.)

## Build it (on a Windows PC, using WSL)

You need Linux tools, so use WSL (Ubuntu) on Windows.

1. **Install WSL**: open PowerShell as admin and run `wsl --install`, then restart and open "Ubuntu".
2. **Install build tools** (in Ubuntu):
   ```
   sudo apt update && sudo apt install -y clang lld make git unzip
   ```
3. **Get the OpenOrbis toolchain**: download the Linux release from
   https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/releases, extract it, then:
   ```
   export OO_PS4_TOOLCHAIN=$HOME/OpenOrbis/PS4Toolchain   # wherever you extracted it
   ```
4. **Get and build the GoldHEN Plugin SDK**:
   ```
   git clone https://github.com/GoldHEN/GoldHEN_Plugins_SDK ~/GoldHEN_Plugins_SDK
   export GOLDHEN_SDK=$HOME/GoldHEN_Plugins_SDK
   make -C $GOLDHEN_SDK
   ```
5. **Build the plugin** inside the official plugins repo (it uses the repo's shared helper code):
   ```
   git clone https://github.com/GoldHEN/GoldHEN_Plugins_Repository ~/GoldHEN_Plugins_Repository
   cp -r mem_probe ~/GoldHEN_Plugins_Repository/plugin_src/
   cd ~/GoldHEN_Plugins_Repository/plugin_src/mem_probe && make
   ```
   The result is `~/GoldHEN_Plugins_Repository/bin/plugins/prx_final/mem_probe.prx`.

Put the two `export` lines in `~/.bashrc` so you don't have to type them again.
If `make` fails, send me the full error.

## Install it on the PS4 (firmware 9.00 + GoldHEN 2.3 or newer)

1. Load GoldHEN, then turn on **GoldHEN Settings → Plugins → Enable plugins**.
2. Turn on GoldHEN's FTP server and connect from your PC (FileZilla works), using port **2121**.
3. Upload `mem_probe.prx` to `/data/GoldHEN/plugins/`.
4. Edit (or create) `/data/GoldHEN/plugins.ini` and add:
   ```
   [default]
   /data/GoldHEN/plugins/mem_probe.prx
   ```
   `[default]` loads it in every game, which is handy for testing several games.
   For Spider-Man only, use its title ID instead: `[CUSA02299]` (US), `[CUSA11993]` or `[CUSA11995]` (Europe/UK).
5. Start the game. After about 15 seconds you'll see "mem_probe running".

## The Spider-Man test (about 20-30 minutes)

Memory use goes up and down as the game streams the city, so the worst moment is what matters:

1. Load your save and swing fast across the city (Midtown and Harlem are the busiest areas).
2. Do a fight with lots of enemies, plus a base or crime event.
3. Watch a cutscene, open the map, and fast-travel once.
4. Hold R1 + TOUCHPAD now and then to see the numbers.
5. Quit the game normally.

Then download over FTP and send me:
- `/data/GoldHEN/mem_probe/<TITLEID>_summary.txt`
- `/data/GoldHEN/mem_probe/<TITLEID>.log`

Do the same for any other game you want the assistant in.

## To remove it

Delete the line from `plugins.ini` (or delete `mem_probe.prx`).
