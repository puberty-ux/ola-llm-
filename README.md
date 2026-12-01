# Ola LLM

An in-game AI assistant for the PS4: press a button combo while playing, and it looks at the screen and tells you what to do next. It starts with Marvel's Spider-Man.

## Ola (the app)

Ola is a PS4 **mini app**: it opens over your paused game (press the PS button), so you never lose your place.

- **Game Help:** looks at your newest Share screenshot and tells you what to do next.
- **Chat:** ask anything about your PS4, games, GoldHEN or homebrew.
- Runs fully on the PS4 (llama.cpp on 6 CPU cores, model in fast direct memory). No PC or internet needed.

**Setup:** put `Qwen_Qwen3.5-0.8B-Q4_K_M.gguf` and `Qwen3.5-0.8B.mmproj-Q8_0.gguf` in `/data/ola/models/`, then install `Ola.pkg` from the [Releases page](../../releases/tag/ola).
Optional: game guides as plain text in `/data/ola/guides/<TITLEID>.txt` (paragraphs separated by blank lines); Ola uses the parts that match your question.

Measured on a PS4 Slim (9.00): model loads in ~10 s, reads ~30 tokens/s, writes ~12 tokens/s.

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


## Web search in Ola

Ola (the small model over your game) can look things up before it answers: it searches DuckDuckGo (Wikipedia as a
backup), reads the best page, and answers from what it found with the sites under the answer. It is on by default;
press Square on the Chat tab to turn it off or on. In Game Help it is used for questions you type or say, not for the
screenshot quick questions. The PS4 needs internet, and the DNS you use must allow normal websites.

## Ola Pro (Qwen3.5-9B)

Ola's PS4 tab switches to **Ola Pro**: Qwen3.5-9B on the PS4's GPU with web research, PS4 tools (it always asks
before changing anything) and voice. It closes the game, because it needs the PS4's memory and graphics chip.
See [pro/README.md](pro/README.md).

## License

GPL-3.0 (see LICENSE). Ola Pro is built from Garlic LLM by Leonardo Alegría (GPL-3.0); libjbc and the Apollo / Nova
Vault approach to PKG installs, cheats and fan control are credited where they are used.
