#pragma once
#include <ctime>

// Rebase UI wall-clock deadlines when the system clock is corrected backwards.
inline void m9RebaseClockDeadlines(time_t now, time_t &once, time_t &five, time_t &ten, time_t &sixty)
{
    if (now < once) once = now - 1; // refresh immediately
    if (now < five) five = now;
    if (now < ten) ten = now;
    if (now < sixty) sixty = now;
}
