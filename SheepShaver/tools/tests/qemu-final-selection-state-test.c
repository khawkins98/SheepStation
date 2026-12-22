#include <assert.h>
#include <string.h>
#include "qemu-final-selection-state.h"

static struct NsQemuFinalSelection ready(void)
{
    struct NsQemuFinalSelection s; memset(&s, 0, sizeof(s));
    ns_qfs_owner(&s, 7);
    assert(ns_qfs_discovered(&s, 0x50324000, 0x1234, 0x50324460,
        0x50324470, 0x50324548, 0x5032462c, 0x50324630, 0x88,
        0x503244d8, 0x503244dc, 0x50324524));
    return s;
}

int main(void)
{
    struct NsQemuFinalSelection s = ready();
    assert(ns_qfs_decision(&s, 0x1000, 0x2000));
    assert(ns_qfs_path(&s, s.full_target));
    assert(ns_qfs_cb(&s, 0x3000, 0x3000));
    assert(ns_qfs_raw_srr0(&s, 0x4000)); assert(ns_qfs_raw_srr1(&s, 0x5000));
    assert(ns_qfs_rfi(&s, 0x4000, 0x5000)); assert(ns_qfs_resume(&s, 0x4000, 0xbeef));
    assert(s.status == NS_QFS_PASS && s.phase == NS_QFS_COMPLETE &&
           s.rows == 1 && s.row[0].complete);
    assert(!ns_qfs_decision(&s, 9, 9) && s.status == NS_QFS_PASS);

    s = ready(); assert(ns_qfs_decision(&s, 1, 1));
    assert(ns_qfs_path(&s, s.fast_target));
    assert(ns_qfs_raw_srr0(&s, 2)); assert(ns_qfs_raw_srr1(&s, 3));
    assert(!ns_qfs_rfi(&s, 4, 3) && s.status == NS_QFS_REJECT);

    s = ready(); s.phase = NS_QFS_DISCOVER;
    assert(!ns_qfs_discovered(&s, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1));
    assert(s.status == NS_QFS_REJECT && !strcmp(s.reason, "ambiguous-signature"));
    s = ready(); assert(!ns_qfs_freeze(&s, NS_QFS_UNAVAILABLE, "spr-unavailable"));
    assert(s.status == NS_QFS_UNAVAILABLE);
    s = ready(); s.rows = NS_QFS_CAP;
    assert(!ns_qfs_decision(&s, 1, 2));
    assert(s.status == NS_QFS_REJECT && s.overflow == 1);
    return 0;
}
