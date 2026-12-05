/* Deterministic contention tests; no game code or sleeps. */
#include <stdint.h>
static uint64_t test_wait_clock(void);
static void test_wait_relax(void);
#define COMBINED_WAIT_TEST 1
#define main recorder_existing_tests
#include "combined_test.c"
#undef main
static uint64_t fake_wait_ns=1000000;
static unsigned release_on_relax;
static bool broken_clock,stopped_clock;
static uint64_t test_wait_clock(void){if(broken_clock)return 0;if(!stopped_clock)fake_wait_ns+=1000;return fake_wait_ns;}
static void test_wait_relax(void){if(release_on_relax&&!--release_on_relax)atomic_flag_clear_explicit(&guard,memory_order_release);}
static void wait_reset(void){
    prepare();recorder_owned=false;broken_clock=stopped_clock=false;release_on_relax=0;fake_wait_ns=1000000;
    atomic_store(&wait_contended,0);atomic_store(&wait_recovered,0);atomic_store(&wait_timeouts,0);atomic_store(&wait_reentrant,0);
    atomic_store(&wait_clock_failures,0);atomic_store(&wait_total_ns,0);atomic_store(&wait_sampled_max_ns,0);atomic_store(&wait_over_budget,0);
}
int main(void){
    recorder_existing_tests();
    wait_reset();assert(lock()&&recorder_owned);assert(!lock()&&recorder_owned);
    assert(atomic_load(&wait_reentrant)==1&&atomic_load(&loss)==1&&!atomic_load(&wait_contended));
    unlock();assert(lock());unlock();
    wait_reset();atomic_flag_test_and_set(&guard);release_on_relax=1;
    assert(lock()&&recorder_owned);assert(atomic_load(&wait_contended)==1&&atomic_load(&wait_recovered)==1&&!atomic_load(&loss));
    assert(atomic_load(&wait_total_ns)>0&&atomic_load(&wait_total_ns)<WAIT_BUDGET_NS);unlock();
    wait_reset();atomic_flag_test_and_set(&guard);assert(!lock()&&!recorder_owned);
    assert(atomic_load(&wait_timeouts)==1&&atomic_load(&loss)==1&&atomic_load(&wait_total_ns)>=WAIT_BUDGET_NS);atomic_flag_clear(&guard);
    wait_reset();atomic_flag_test_and_set(&guard);broken_clock=true;assert(!lock());
    assert(atomic_load(&wait_clock_failures)==1&&atomic_load(&loss)==1);atomic_flag_clear(&guard);
    wait_reset();atomic_flag_test_and_set(&guard);stopped_clock=true;assert(!lock());
    assert(atomic_load(&wait_timeouts)==1&&atomic_load(&loss)==1);atomic_flag_clear(&guard);
    puts("Bounded recorder wait: uncontended acquisition, same-thread fallback without unlocking owner, recovered short contention, timed fallback, failed/stopped clock, independent attempt cap: PASS");
    return 0;
}
