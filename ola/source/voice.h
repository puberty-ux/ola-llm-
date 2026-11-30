// Voice input for Ola: hold R2, speak into the headset (DualShock 4 jack) or a USB mic, release.
// The microphone is read at 16 kHz on its own thread; Whisper (tiny, on the CPU) turns it into text on another.
#pragma once
#include <string>

namespace voice {
bool available();                 // a Whisper model file is there
bool start(int user_id);          // opens the mic and starts recording; false (and error()) if it can't
void stop();                      // stops recording and starts transcribing in the background
bool recording();
bool transcribing();
float level();                    // 0..1, the loudness of the last moment (for the meter)
float seconds();                  // recorded so far
// The text once transcription has finished (true once; empty text = nothing understood)
bool result(std::string &text);
std::string error();
bool test_wav(const char *path);  // (emulator test) transcribe a 16 kHz mono 16-bit WAV file as if it was spoken
}
