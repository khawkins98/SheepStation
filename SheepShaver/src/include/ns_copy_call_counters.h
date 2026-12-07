#ifndef NS_COPY_CALL_COUNTERS_H
#define NS_COPY_CALL_COUNTERS_H
#include <stdint.h>

namespace newsheep { namespace copywindow {
// Accounting only. These counters never decide admission, translate an EA or
// issue a read. Unknown future statuses and lanes get explicit bounded bins.
struct Counters {
    static const unsigned status_bins=11; // Existing statuses0..9, unknown10.
    uint64_t visits, cheap[4], eligible, after_cap, prefilter_attempts;
    uint64_t prefilter_status[status_bins], prefix[3], full_attempts;
    uint64_t full_status[status_bins], custody, model_refused, matched;
    uint64_t site_auth[2], endpoint_attempts, endpoint_status[status_bins], endpoint_custody;
    Counters(): visits(0), cheap(), eligible(0), after_cap(0), prefilter_attempts(0),
        prefilter_status(), prefix(), full_attempts(0), full_status(), custody(0),
        model_refused(0), matched(0), site_auth(), endpoint_attempts(0),
        endpoint_status(), endpoint_custody(0) {}
    static unsigned status_index(unsigned value) { return value<10 ? value : 10; }
    static uint64_t total(const uint64_t *values,unsigned size) {
        uint64_t result=0;for(unsigned i=0;i<size;++i)result+=values[i];return result;
    }
    bool conserved() const {
        return visits==total(cheap,4)+eligible &&
            eligible==after_cap+prefilter_attempts &&
            prefilter_attempts==total(prefilter_status,status_bins) &&
            prefilter_status[0]==total(prefix,3) && prefix[2]==full_attempts &&
            full_attempts==total(full_status,status_bins) &&
            full_status[0]==custody+model_refused+matched &&
            endpoint_attempts==total(endpoint_status,status_bins) &&
            endpoint_custody<=endpoint_status[0];
    }
};
} }
#endif
