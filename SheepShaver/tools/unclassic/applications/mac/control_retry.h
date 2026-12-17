#ifndef UNCLASSIC_CONTROL_RETRY_H
#define UNCLASSIC_CONTROL_RETRY_H

#include "bridge.h"

/*
 * Handle pending MenuSelect end cleanup on the next pump or after MenuSelect.
 * On UC3_ERR_BUSY, retain *pendingMenuEnd = 1 so the caller retries cleanly.
 * On UC3_ERR_DISCONNECTED or UC3_ERR_BAD_GRANT, clear pendingMenuEnd without
 * prematurely stopping so Acquire can deliver queued UC3H_CLOSED(0).
 */
static inline void uc3_retry_menu_end(Uc3Session *s, int *pendingMenuEnd, int *shouldStop)
{
    *shouldStop = 0;
    if (!pendingMenuEnd || !*pendingMenuEnd) return;
    if (!s || !s->attached || !s->grant) {
        *pendingMenuEnd = 0;
        return;
    }
    if (uc3_input_menu(s, 0)) {
        *pendingMenuEnd = 0;
    } else if (uc3_last_err_is(s, UC3_ERR_BUSY)) {
        *pendingMenuEnd = 1;
    } else if (uc3_last_err_is(s, UC3_ERR_DISCONNECTED) ||
               uc3_last_err_is(s, UC3_ERR_BAD_GRANT)) {
        *pendingMenuEnd = 0;
    } else {
        *pendingMenuEnd = 0;
        *shouldStop = 1;
    }
}

static inline void uc3_after_menu_select(Uc3Session *s, int tracking,
                                         int *pendingMenuEnd, int *shouldStop)
{
    *shouldStop = 0;
    if (!tracking || !s || !s->attached || !s->grant || !pendingMenuEnd) return;
    *pendingMenuEnd = 1;
    uc3_retry_menu_end(s, pendingMenuEnd, shouldStop);
}

/*
 * Attempt a pause/resume transition. On UC3_ERR_BUSY set *deferPump = 1 to retry
 * next pump without dropping the session. On UC3_ERR_DISCONNECTED fall through
 * so uc3_acquire() drains queued UC3H_CLOSED(reason) rather than calling stop().
 */
static inline void uc3_retry_pause(Uc3Session *s, int shouldPause, int *paused,
                                   int *didChange, int *deferPump, int *shouldStop)
{
    *didChange = 0;
    *deferPump = 0;
    *shouldStop = 0;
    if (uc3_pause(s, shouldPause)) {
        *paused = shouldPause;
        *didChange = 1;
    } else if (uc3_last_err_is(s, UC3_ERR_BUSY)) {
        *deferPump = 1;
    } else if (!uc3_last_err_is(s, UC3_ERR_DISCONNECTED)) {
        *shouldStop = 1;
    }
}

/*
 * Classify a failed uc3_resize(): retain *pendingResize = 1 for retry on
 * UC3_ERR_BUSY, let uc3_acquire() drain queued UC3H_CLOSED on DISCONNECTED,
 * and beep only on other local/protocol failures.
 */
static inline void uc3_classify_resize_failure(const Uc3Session *s,
                                               int *pendingResize,
                                               int *shouldBeep)
{
    if (pendingResize) *pendingResize = 0;
    if (shouldBeep) *shouldBeep = 0;
    if (!s) return;
    if (uc3_last_err_is(s, UC3_ERR_BUSY)) {
        if (pendingResize) *pendingResize = 1;
    } else if (!uc3_last_err_is(s, UC3_ERR_DISCONNECTED) && s->last_error != 0u) {
        if (shouldBeep) *shouldBeep = 1;
    }
}

static inline int uc3_retry_resize(Uc3Session *s, uint32_t buf_addr, uint32_t buf_len,
                                   uint16_t width, uint16_t height, uint16_t row_bytes,
                                   uint8_t pixel_depth, int *pendingResize,
                                   int *shouldBeep)
{
    if (pendingResize) *pendingResize = 0;
    if (shouldBeep) *shouldBeep = 0;
    if (uc3_resize(s, buf_addr, buf_len, width, height, row_bytes, pixel_depth)) {
        return 1;
    }
    uc3_classify_resize_failure(s, pendingResize, shouldBeep);
    return 0;
}

enum {
    UC3_INBOX_STEP_OK = 0,
    UC3_INBOX_STEP_RETRY = 1,
    UC3_INBOX_STEP_FAIL = 2
};

/*
 * Send one InboxPut chunk with bounded retry classification on transient
 * UC3_ERR_BUSY. Returns UC3_INBOX_STEP_OK on delivery (resetting *busy_retries),
 * UC3_INBOX_STEP_RETRY while *busy_retries < max_retries, or UC3_INBOX_STEP_FAIL
 * on non-busy error or exhausted retries (resetting *busy_retries).
 */
static inline int uc3_retry_inbox_put(Uc3Session *s, uint32_t buf_addr, uint32_t chunk_len,
                                      uint32_t total_len, uint32_t offset, const char *name,
                                      int commit, uint32_t *busy_retries, uint32_t max_retries)
{
    if (uc3_inbox_put(s, buf_addr, chunk_len, total_len, offset, name, commit)) {
        if (busy_retries) *busy_retries = 0u;
        return UC3_INBOX_STEP_OK;
    }
    if (uc3_last_err_is(s, UC3_ERR_BUSY) && busy_retries && *busy_retries < max_retries) {
        (*busy_retries)++;
        return UC3_INBOX_STEP_RETRY;
    }
    if (busy_retries) *busy_retries = 0u;
    return UC3_INBOX_STEP_FAIL;
}

#endif
