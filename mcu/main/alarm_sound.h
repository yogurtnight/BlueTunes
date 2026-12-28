#pragma once

// The timer's beeps. Headphones: three short ones every second, about as loud
// as music. Speaker: longer, harsher ones at two pitches, to wake somebody up.
// Music is paused for them; until it is, it gets quieter.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { uint32_t Frame, Phase; } AlarmTone_t;      // {0}: the next beep comes at once

enum { kAlarm_HeadphonePeak = 9000 };
void AlarmSound_Add(AlarmTone_t *pTone, int16_t *pSamples, size_t Frames, uint32_t Rate, uint16_t Peak, bool Speaker);

// The music's level. Player task only. On: lowers it, off: brings it back.
void AlarmSound_Duck(int16_t *pSamples, size_t Frames, bool On, bool Speaker);
bool AlarmSound_IsBusy(void);           // the music isn't back at its level yet
