# Ola Pro

Qwen3.5-9B on the PS4's GPU, as a full app (it closes the running game). Built from
[Garlic LLM](https://github.com/leonardo-alegria/garlic-llm) by Leonardo Alegría (GPL-3.0), pinned in
`GARLIC_COMMIT`, with Ola's changes:

- `src/ola_pro.inc`: the PS4 tools the model can call (system info, games, files, fan threshold, GoldHEN plugins and
  cheats, update blocking, save backups, web search and page reading). Every change shows an "Allow this?" page first.
  Also the model files: found in `/data/ola/models`, joined from `.part` files copied over FTP, or downloaded from the
  `qwen-models` release with resume.
- `patch_garlic.py`: exact-text patches to Garlic's sources (name, title ID OLAL00011, the tool loop, the prompt with
  Ola's PS4 notes, settings in `/data/ola`, violet theme).
- `make_brand.py`: the icon, background and logo in `brand/`.

Built by `.github/workflows/pro.yml` (released as `ola-pro`). Ola (the mini app) carries `OlaPro.pkg` and installs it
the first time you switch from its PS4 tab.

Model files (`qwen-models` release, from Garlic LLM 1.19's package): Qwen3.5-9B (Apache-2.0), Parakeet TDT 0.6B v3
(CC-BY-4.0, NVIDIA), Chatterbox (MIT, Resemble AI).
