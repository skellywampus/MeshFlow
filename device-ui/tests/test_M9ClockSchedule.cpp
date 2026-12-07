#include "graphics/common/M9ClockSchedule.h"
#include <doctest/doctest.h>

TEST_CASE("backward time corrections immediately refresh the M9 clock and rebase periodic work")
{
    time_t one = 10000, five = 9998, ten = 9995, sixty = 9980;
    m9RebaseClockDeadlines(6400, one, five, ten, sixty);
    CHECK(one == 6399);
    CHECK(five == 6400);
    CHECK(ten == 6400);
    CHECK(sixty == 6400);
    CHECK(6400 - one >= 1);
    m9RebaseClockDeadlines(6401, one, five, ten, sixty);
    CHECK(one == 6399);
    CHECK(five == 6400);
}
