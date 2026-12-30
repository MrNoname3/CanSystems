#include "reconnectBackoff.hpp"
#include "BDDTest.h"

// The growing wait between reconnect attempts: how far it climbs, when it starts over, and what it
// makes of a rung carried across a reset.

bool test_the_first_attempt_uses_the_first_rung() {
  IT("a fresh backoff waits the shortest delay");
  ReconnectBackoff backoff;
  IS_EQUAL(backoff.getStepIndex(), 0U);
  IS_EQUAL(backoff.getDelayMs(), ReconnectBackoff::delaysMs[0]);
  END_IT
}

bool test_each_failure_climbs_one_rung() {
  IT("every failed attempt moves one rung up the ladder");
  ReconnectBackoff backoff;
  backoff.onFailure();
  IS_EQUAL(backoff.getDelayMs(), ReconnectBackoff::delaysMs[1]);
  backoff.onFailure();
  IS_EQUAL(backoff.getDelayMs(), ReconnectBackoff::delaysMs[2]);
  END_IT
}

bool test_the_ladder_saturates_at_the_top() {
  IT("failures past the top rung keep the ceiling instead of wrapping");
  ReconnectBackoff backoff;
  for(uint8_t i = 0U; i < (ReconnectBackoff::stepCount + 5U); i++) {
    backoff.onFailure();
  }
  IS_EQUAL(backoff.getStepIndex(), ReconnectBackoff::stepCount - 1U);
  IS_EQUAL(backoff.getDelayMs(), ReconnectBackoff::delaysMs[ReconnectBackoff::stepCount - 1U]);
  END_IT
}

bool test_success_starts_the_ladder_over() {
  IT("a connection that has proven itself drops the wait back to the first rung");
  ReconnectBackoff backoff;
  backoff.onFailure();
  backoff.onFailure();
  backoff.onSuccess();
  IS_EQUAL(backoff.getStepIndex(), 0U);
  IS_EQUAL(backoff.getDelayMs(), ReconnectBackoff::delaysMs[0]);
  END_IT
}

bool test_a_stored_rung_is_adopted() {
  IT("a rung carried across a reset is picked up where it left off");
  ReconnectBackoff backoff;
  backoff.restore(2U);
  IS_EQUAL(backoff.getStepIndex(), 2U);
  IS_EQUAL(backoff.getDelayMs(), ReconnectBackoff::delaysMs[2]);
  END_IT
}

bool test_a_corrupted_rung_is_clamped_to_the_ceiling() {
  IT("a stored rung past the ladder is clamped instead of reading out of bounds");
  ReconnectBackoff backoff;
  backoff.restore(200U);
  IS_EQUAL(backoff.getStepIndex(), ReconnectBackoff::stepCount - 1U);
  IS_EQUAL(backoff.getDelayMs(), ReconnectBackoff::delaysMs[ReconnectBackoff::stepCount - 1U]);
  END_IT
}

bool test_a_wait_runs_from_the_end_of_the_attempt() {
  IT("an attempt that takes longer than the wait still owes the whole of the next one");
  ReconnectBackoff backoff;
  constexpr uint32_t failedMs = 60000U;                             // The attempt itself went on for far longer than a rung.
  backoff.onFailure();
  backoff.startWait(failedMs);
  IS_FALSE(backoff.isDue(failedMs));
  IS_FALSE(backoff.isDue(failedMs + ReconnectBackoff::delaysMs[1]));
  IS_TRUE(backoff.isDue(failedMs + ReconnectBackoff::delaysMs[1] + 1U));
  END_IT
}

bool test_a_long_outage_owes_no_wait() {
  IT("a link that comes back after a long outage may be tried at once");
  ReconnectBackoff backoff;
  backoff.startWait(1000U);
  IS_TRUE(backoff.isDue(1000U + Time::minToMs(10U)));
  END_IT
}

bool test_the_wait_survives_the_clock_wrapping() {
  IT("a wait that spans the wrap of millis() is still a whole wait");
  ReconnectBackoff backoff;
  constexpr uint32_t startMs = UINT32_MAX - 1000U;
  backoff.startWait(startMs);
  IS_FALSE(backoff.isDue(startMs + 2000U));
  IS_TRUE(backoff.isDue(startMs + ReconnectBackoff::delaysMs[0] + 1U));
  END_IT
}

int main() {
  SUITE("ReconnectBackoff");
  test_the_first_attempt_uses_the_first_rung();
  test_each_failure_climbs_one_rung();
  test_the_ladder_saturates_at_the_top();
  test_success_starts_the_ladder_over();
  test_a_stored_rung_is_adopted();
  test_a_corrupted_rung_is_clamped_to_the_ceiling();
  test_a_wait_runs_from_the_end_of_the_attempt();
  test_a_long_outage_owes_no_wait();
  test_the_wait_survives_the_clock_wrapping();
  FINISH
}
