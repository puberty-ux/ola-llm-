// Switching from Ola (over the game) to Ola Pro (Qwen3.5-9B, a full app). See pro_switch.cpp.
#pragma once
#include <string>

bool pro_installed();            // Ola Pro is on the PS4
bool pro_bundled();              // this Ola package carries OlaPro.pkg
int pro_install(std::string &msg);   // 0 installed, 1 still installing, -1 failed (msg says what to do)
int pro_launch(std::string &msg);    // closes the game and starts Ola Pro; -1 failed
