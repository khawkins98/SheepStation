#define UNCLASSIC_V3_HOST_TEST 1

#include "control_retry.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int busy_pause_left;
    int busy_resume_left;
    int busy_menu_end_left;
    int busy_resize_left;
    int busy_inbox_left;
    uint16_t fail_inbox_err;
    int disconnect_pause;
    int disconnect_menu_end;
    int disconnect_resize;
    int queue_closed_exit_ok;
    int close_calls;
    int pause_calls;
    int pause_ok;
    int menu_end_ok;
    int resize_ok;
    int inbox_calls;
    int inbox_ok;
    int last_paused_arg;
} MockState;

static void mock_transport(const uint8_t *pstr_msg, uint32_t out_regs[4], void *ctx)
{
    MockState *st = (MockState *)ctx;
    memset(out_regs, 0, sizeof(uint32_t) * 4u);
    const uint8_t op = pstr_msg[1u + 13u];
    const uint16_t flags = uc3_get_be16(pstr_msg + 1u + 14u);

    if (op == UC3_OP_CLOSE) {
        st->close_calls++;
        out_regs[0] = UC3_OK_TAG;
        return;
    }

    if (op == UC3_OP_PAUSE) {
        st->pause_calls++;
        if (st->disconnect_pause) {
            out_regs[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
            return;
        }
        int *busy = flags ? &st->busy_pause_left : &st->busy_resume_left;
        if (*busy > 0) {
            (*busy)--;
            out_regs[0] = uc3_make_err(UC3_ERR_BUSY);
            return;
        }
        st->pause_ok++;
        st->last_paused_arg = flags ? 1 : 0;
        out_regs[0] = UC3_OK_TAG;
        out_regs[1] = (uint32_t)st->last_paused_arg;
        return;
    }

    if (op == UC3_OP_INPUT && flags == UC3_INPUT_MENU) {
        const uint8_t active = pstr_msg[1u + UC3_HDR_LEN];
        if (active == 0u) {
            if (st->disconnect_menu_end) {
                out_regs[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
                return;
            }
            if (st->busy_menu_end_left > 0) {
                st->busy_menu_end_left--;
                out_regs[0] = uc3_make_err(UC3_ERR_BUSY);
                return;
            }
            st->menu_end_ok++;
        }
        out_regs[0] = UC3_OK_TAG;
        return;
    }

    if (op == UC3_OP_RESIZE) {
        if (st->disconnect_resize) {
            out_regs[0] = uc3_make_err(UC3_ERR_DISCONNECTED);
            return;
        }
        if (st->busy_resize_left > 0) {
            st->busy_resize_left--;
            out_regs[0] = uc3_make_err(UC3_ERR_BUSY);
            return;
        }
        st->resize_ok++;
        out_regs[0] = UC3_OK_TAG;
        out_regs[1] = 3u;
        return;
    }

    if (op == UC3_OP_ACQUIRE) {
        if (st->queue_closed_exit_ok) {
            st->queue_closed_exit_ok = 0;
            out_regs[0] = UC3_OK_TAG | UC3_ACQ_CLOSED;
            out_regs[1] = UC3_CLOSE_APP_EXIT_OK;
            return;
        }
        out_regs[0] = UC3_OK_TAG;
        return;
    }

    if (op == UC3_OP_INBOX_PUT) {
        st->inbox_calls++;
        if (st->fail_inbox_err != 0u) {
            out_regs[0] = uc3_make_err(st->fail_inbox_err);
            return;
        }
        if (st->busy_inbox_left > 0) {
            st->busy_inbox_left--;
            out_regs[0] = uc3_make_err(UC3_ERR_BUSY);
            return;
        }
        st->inbox_ok++;
        out_regs[0] = UC3_OK_TAG;
        return;
    }

    out_regs[0] = uc3_make_err(UC3_ERR_UNSUPPORTED);
}

static Uc3Session make_session(MockState *st)
{
    Uc3Session s;
    memset(&s, 0, sizeof s);
    s.session_id = 1u;
    s.generation = 1u;
    s.grant = 42u;
    s.attached = 1u;
    s.transport = mock_transport;
    s.transport_ctx = st;
    return s;
}

static void test_pause_resume_two_encoded_busys_each(void)
{
    MockState st;
    memset(&st, 0, sizeof st);
    st.busy_pause_left = 2;
    st.busy_resume_left = 2;
    Uc3Session s = make_session(&st);

    int paused = 0, didChange = 0, deferPump = 0, shouldStop = 0;
    for (int i = 0; i < 2; i++) {
        uc3_retry_pause(&s, 1, &paused, &didChange, &deferPump, &shouldStop);
        assert(deferPump == 1 && didChange == 0 && shouldStop == 0 && paused == 0);
        assert(uc3_last_err_is(&s, UC3_ERR_BUSY));
    }
    uc3_retry_pause(&s, 1, &paused, &didChange, &deferPump, &shouldStop);
    assert(deferPump == 0 && didChange == 1 && shouldStop == 0 && paused == 1);
    assert(st.pause_ok == 1 && st.last_paused_arg == 1);

    for (int i = 0; i < 2; i++) {
        uc3_retry_pause(&s, 0, &paused, &didChange, &deferPump, &shouldStop);
        assert(deferPump == 1 && didChange == 0 && shouldStop == 0 && paused == 1);
    }
    uc3_retry_pause(&s, 0, &paused, &didChange, &deferPump, &shouldStop);
    assert(deferPump == 0 && didChange == 1 && shouldStop == 0 && paused == 0);
    assert(st.pause_ok == 2 && st.last_paused_arg == 0);
    assert(st.close_calls == 0);
}

static void test_menu_end_two_encoded_busys_and_depth_events(void)
{
    MockState st;
    memset(&st, 0, sizeof st);
    st.busy_menu_end_left = 2;
    Uc3Session s = make_session(&st);

    int pendingMenuEnd = 0, shouldStop = 0;
    uc3_after_menu_select(&s, 1, &pendingMenuEnd, &shouldStop);
    assert(pendingMenuEnd == 1 && shouldStop == 0 && st.menu_end_ok == 0);
    assert(uc3_last_err_is(&s, UC3_ERR_BUSY));

    /* Simulate same-depth pump and depth-change pump preserving pendingMenuEnd. */
    uc3_retry_menu_end(&s, &pendingMenuEnd, &shouldStop);
    assert(pendingMenuEnd == 1 && shouldStop == 0 && st.menu_end_ok == 0);

    /* Next pump succeeds: exactly one menu_end delivered, zero Close. */
    uc3_retry_menu_end(&s, &pendingMenuEnd, &shouldStop);
    assert(pendingMenuEnd == 0 && shouldStop == 0 && st.menu_end_ok == 1);

    /* Subsequent pump with pendingMenuEnd==0 sends no extra menu_end. */
    uc3_retry_menu_end(&s, &pendingMenuEnd, &shouldStop);
    assert(pendingMenuEnd == 0 && shouldStop == 0 && st.menu_end_ok == 1);
    assert(st.close_calls == 0);
}

static void test_menu_end_focus_loss_sets_bad_grant_no_stop(void)
{
    MockState st;
    memset(&st, 0, sizeof st);
    st.busy_menu_end_left = 2;
    Uc3Session s = make_session(&st);

    int pendingMenuEnd = 0, shouldStop = 0;
    uc3_after_menu_select(&s, 1, &pendingMenuEnd, &shouldStop);
    assert(pendingMenuEnd == 1 && shouldStop == 0);

    /* Focus revoked clears grant; prereq error updates last_error accurately. */
    s.grant = 0u;
    assert(!uc3_input_menu(&s, 0));
    assert(uc3_last_err_is(&s, UC3_ERR_BAD_GRANT));
    uc3_retry_menu_end(&s, &pendingMenuEnd, &shouldStop);
    assert(pendingMenuEnd == 0 && shouldStop == 0 && st.menu_end_ok == 0);
    assert(st.close_calls == 0);
}

static void test_disconnect_delivers_queued_closed_exit_ok(void)
{
    MockState st;
    memset(&st, 0, sizeof st);
    st.disconnect_menu_end = 1;
    st.disconnect_pause = 1;
    st.queue_closed_exit_ok = 1;
    Uc3Session s = make_session(&st);

    int pendingMenuEnd = 1, paused = 0, didChange = 0, deferPump = 0, shouldStop = 0;
    uc3_retry_menu_end(&s, &pendingMenuEnd, &shouldStop);
    assert(pendingMenuEnd == 0 && shouldStop == 0);

    uc3_retry_pause(&s, 1, &paused, &didChange, &deferPump, &shouldStop);
    assert(deferPump == 0 && didChange == 0 && shouldStop == 0 && paused == 0);

    Uc3AcquireResult acq;
    assert(uc3_acquire(&s, 0, &acq) == 1);
    assert((acq.flags & UC3_ACQ_CLOSED) != 0);
    assert(acq.close_reason == UC3_CLOSE_APP_EXIT_OK);
    assert(st.close_calls == 0);
}

static void test_resize_two_encoded_busys_then_commit(void)
{
    MockState st;
    memset(&st, 0, sizeof st);
    st.busy_resize_left = 2;
    Uc3Session s = make_session(&st);

    uint16_t rb = 0;
    uint32_t blen = 0;
    assert(uc3_valid_geometry(1536u, 1152u, 32u, &rb, &blen));

    int pendingResize = 0, shouldBeep = 0;
    Uc3AcquireResult acq;
    for (int i = 0; i < 2; i++) {
        assert(uc3_retry_resize(&s, 0x05000000u, blen, 1536u, 1152u, rb, 32u,
                                &pendingResize, &shouldBeep) == 0);
        assert(pendingResize == 1 && shouldBeep == 0 && st.resize_ok == 0);
        assert(uc3_last_err_is(&s, UC3_ERR_BUSY));
        /* Interleave pump Acquire while surface stays on old size; must not close. */
        assert(uc3_acquire(&s, 0, &acq) == 1);
        assert(acq.flags == 0u);
    }
    assert(uc3_retry_resize(&s, 0x05000000u, blen, 1536u, 1152u, rb, 32u,
                            &pendingResize, &shouldBeep) == 1);
    assert(pendingResize == 0 && shouldBeep == 0 && st.resize_ok == 1);
    assert(s.generation == 3u && st.close_calls == 0);
}

static void test_resize_disconnect_defers_to_acquire_closed(void)
{
    MockState st;
    memset(&st, 0, sizeof st);
    st.disconnect_resize = 1;
    st.queue_closed_exit_ok = 1;
    Uc3Session s = make_session(&st);

    uint16_t rb = 0;
    uint32_t blen = 0;
    assert(uc3_valid_geometry(1536u, 1152u, 32u, &rb, &blen));

    int pendingResize = 1, shouldBeep = 1;
    assert(uc3_retry_resize(&s, 0x05000000u, blen, 1536u, 1152u, rb, 32u,
                            &pendingResize, &shouldBeep) == 0);
    assert(pendingResize == 0 && shouldBeep == 0 && st.resize_ok == 0);
    assert(uc3_last_err_is(&s, UC3_ERR_DISCONNECTED));

    /* Test uc3_open_url & uc3_inbox_put host validation helpers. */
    assert(uc3_open_url(&s, 0x00001000u, 20u) == 0);
    assert(uc3_last_err_is(&s, UC3_ERR_INVALID_ARG));
    assert(uc3_inbox_put(&s, 0x05000000u, 4u, 4u, 0u, "", 1) == 0);
    assert(uc3_last_err_is(&s, UC3_ERR_INVALID_ARG));

    Uc3AcquireResult acq;
    assert(uc3_acquire(&s, 0, &acq) == 1);
    assert((acq.flags & UC3_ACQ_CLOSED) != 0);
    assert(acq.close_reason == UC3_CLOSE_APP_EXIT_OK);
    assert(st.close_calls == 0);
}

static void test_inbox_put_busy_retry_and_exhaustion(void)
{
    MockState st;
    memset(&st, 0, sizeof st);
    st.busy_inbox_left = 3;
    Uc3Session s = make_session(&st);

    uint32_t retries = 0u;
    for (int i = 0; i < 3; i++) {
        assert(uc3_retry_inbox_put(&s, 0x05000000u, 16u, 32u, 0u, "doc.txt", 0,
                                   &retries, 4u) == UC3_INBOX_STEP_RETRY);
        assert(retries == (uint32_t)(i + 1) && uc3_last_err_is(&s, UC3_ERR_BUSY));
    }
    assert(uc3_retry_inbox_put(&s, 0x05000000u, 16u, 32u, 0u, "doc.txt", 0,
                               &retries, 4u) == UC3_INBOX_STEP_OK);
    assert(retries == 0u && st.inbox_ok == 1);

    /* Exhausted retries fail and reset counter so the caller can advance the queue. */
    st.busy_inbox_left = 10;
    for (uint32_t i = 0; i < 2u; i++) {
        assert(uc3_retry_inbox_put(&s, 0x05000000u, 16u, 32u, 16u, "doc.txt", 1,
                                   &retries, 2u) == UC3_INBOX_STEP_RETRY);
        assert(retries == i + 1u);
    }
    assert(uc3_retry_inbox_put(&s, 0x05000000u, 16u, 32u, 16u, "doc.txt", 1,
                               &retries, 2u) == UC3_INBOX_STEP_FAIL);
    assert(retries == 0u && uc3_last_err_is(&s, UC3_ERR_BUSY));

    /* Non-busy error fails immediately without retrying. */
    st.busy_inbox_left = 0;
    st.fail_inbox_err = UC3_ERR_OVERFLOW;
    assert(uc3_retry_inbox_put(&s, 0x05000000u, 16u, 32u, 0u, "doc.txt", 1,
                               &retries, 4u) == UC3_INBOX_STEP_FAIL);
    assert(retries == 0u && uc3_last_err_is(&s, UC3_ERR_OVERFLOW));
    assert(st.close_calls == 0);
}

int main(void)
{
    test_pause_resume_two_encoded_busys_each();
    test_menu_end_two_encoded_busys_and_depth_events();
    test_menu_end_focus_loss_sets_bad_grant_no_stop();
    test_disconnect_delivers_queued_closed_exit_ok();
    test_resize_two_encoded_busys_then_commit();
    test_resize_disconnect_defers_to_acquire_closed();
    test_inbox_put_busy_retry_and_exhaustion();
    printf("test_client_retry OK\n");
    return 0;
}
