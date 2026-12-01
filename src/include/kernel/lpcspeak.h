#include "types.h"
#ifndef LPCSPEAK_H
#define LPCSPEAK_H
void speaker_error();
void speaker_sound_panic();
void speaker_stop();
void speaker_sound_ok();
void SpeakerBlip();

void speaker_sound_assert();
void speaker_sound_halt();

#endif