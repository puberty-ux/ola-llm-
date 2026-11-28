# Ola LLM

An in-game AI assistant for the PS4: press a button combo while playing, and it looks at the screen and tells you what to do next. It starts with Marvel's Spider-Man.

## Plan

1. **Memory test** (`mem_probe/`): a GoldHEN plugin that measures how much GPU memory a game leaves free. This decides whether the AI can run on the PS4 itself.
2. **In-game plugin**: a button combo that freezes the game, grabs the frame, shows the answer in a box on screen, and resumes.
3. **The AI**:
   - If there's room: a small vision model (Qwen3.5-0.8B or 2B) running on the PS4's GPU, based on [Garlic LLM](https://github.com/leonardo-alegria/garlic-llm)'s engine.
   - If not: the same plugin sends the screenshot over Wi-Fi to a PC or phone running a bigger model.
4. **Game knowledge packs**: story, mechanics and walkthrough notes per game, so the answers are accurate.

## Requirements

A PS4 with GoldHEN 2.3 or newer (plugins enabled). Developed for firmware 9.00.

## Credits

The plugin approach follows [vcfg](https://github.com/Melnikoff07/vcfg) and the [GoldHEN plugins](https://github.com/GoldHEN/GoldHEN_Plugins_Repository). The planned GPU engine builds on [Garlic LLM](https://github.com/leonardo-alegria/garlic-llm) (GPL-3.0).
