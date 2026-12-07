/* Production-shared USB/ADB mouse-button transition gate (#890). */
#include "../../../shared/include/adb_button_queue.h"

#include <assert.h>
#include <stdio.h>

static int n_pass;
#define CHECK(c) do { assert(c); n_pass++; } while (0)

int main()
{
	ADBMouseButtonQueue q;
	adb_mouse_button_queue_reset(&q);
	CHECK(q.last_reported == 0 && q.pending.current == 0 && q.pending.count == 0);

	// RED on origin/main's NewWorld bridge: current/last masks made this complete
	// press+release burst look idle. One Talk now consumes one ordered transition.
	CHECK(adb_mouse_button_queue_set(&q, 0, true));
	CHECK(adb_mouse_button_queue_set(&q, 0, false));
	uint8_t previous = 0xff, current = 0xff;
	CHECK(adb_mouse_button_queue_next(&q, &previous, &current));
	CHECK(previous == 0 && current == 1);
	uint8_t reply[3] = {0, 0, 0};
	adb_mouse_button_queue_encode(current, false, reply);
	CHECK((reply[0] & 0x80) == 0 && (reply[1] & 0x80) != 0);
	CHECK(adb_mouse_button_queue_next(&q, &previous, &current));
	CHECK(previous == 1 && current == 0);
	reply[0] = reply[1] = 0;
	adb_mouse_button_queue_encode(current, false, reply);
	CHECK((reply[0] & 0x80) != 0 && (reply[1] & 0x80) != 0);
	CHECK(!adb_mouse_button_queue_next(&q, &previous, &current));

	// Duplicate host state is not another guest edge; whole masks retain ordering
	// when two buttons change before the guest polls.
	CHECK(!adb_mouse_button_queue_set(&q, 0, false));
	CHECK(q.pending.duplicates_coalesced == 1);
	CHECK(adb_mouse_button_queue_set(&q, 0, true));
	CHECK(adb_mouse_button_queue_set(&q, 1, true));
	CHECK(adb_mouse_button_queue_set(&q, 0, false));
	CHECK(adb_mouse_button_queue_next(&q, NULL, &current) && current == 1);
	CHECK(adb_mouse_button_queue_next(&q, NULL, &current) && current == 3);
	CHECK(adb_mouse_button_queue_next(&q, NULL, &current) && current == 2);

	// Overflow preserves the oldest bounded prefix, counts every dropped middle
	// transition, then converges to the authoritative newest state.
	adb_mouse_button_queue_reset(&q);
	for (int i = 0; i < MOUSE_BUTTON_QUEUE_CAPACITY + 1; i++)
		CHECK(adb_mouse_button_queue_set(&q, 0, (i & 1) == 0));
	CHECK(q.pending.count == MOUSE_BUTTON_QUEUE_CAPACITY);
	CHECK(q.pending.overflow_dropped == 1 && q.pending.needs_convergence);
	for (int i = 0; i < MOUSE_BUTTON_QUEUE_CAPACITY; i++) {
		CHECK(adb_mouse_button_queue_next(&q, NULL, &current));
		CHECK(current == ((i & 1) ? 0 : 1));
	}
	CHECK(adb_mouse_button_queue_next(&q, NULL, &current) && current == 1);
	CHECK(!adb_mouse_button_queue_next(&q, NULL, &current));
	CHECK(q.pending.transitions_in == MOUSE_BUTTON_QUEUE_CAPACITY + 1);
	CHECK(q.pending.transitions_out == MOUSE_BUTTON_QUEUE_CAPACITY + 1);

	adb_mouse_button_queue_reset(&q);
	CHECK(q.pending.transitions_in == 0 && q.pending.overflow_dropped == 0 &&
	      q.last_reported == 0);

	printf("test_mouse_button_queue: RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
