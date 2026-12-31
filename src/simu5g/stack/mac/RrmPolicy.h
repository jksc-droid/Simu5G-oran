#ifndef __SIMU5G_RRMPOLICY_H_
#define __SIMU5G_RRMPOLICY_H_

#include <algorithm>

#include "simu5g/common/LteCommon.h"

namespace simu5g {

// RRM policy of one UE (E2/RIC path) or one DRB (RicPolicySweepApp), enforced per TTI by
// RicManagedScheduler with 3GPP RRMPolicyRatio semantics (TS 28.541), per direction:
//   dedicated: share of the cell's PRBs reserved for it; the part it does not use stays unused
//              (not given to anyone else);
//   min:       guaranteed share, served before the proportional-fair pass; the part it does not use
//              is shared with the others;
//   max:       cap on its total share.
// Units are PER MILLE of the cell's PRBs (0-1000), not percent: with ~50 DRBs a DRB's fair share is
// only ~20 per mille, so percent had too little resolution in the range where the cap has an effect
// (see doc/fixes/2026-09-22-drl-dataset-per-direction-policy.md). The E2/RIC path still speaks
// percent (E2SM-RC) and converts with fromPercent(). Invariant (clamped by normalize()):
// dedicated <= min <= max.
struct RrmPolicy {
    struct Ratios {
        int minPermille = 0;
        int maxPermille = 1000;
        int dedicatedPermille = 0;
        // Only in ricSharingMode = PF: multiplies the PF score, i.e. changes who goes first, not how many PRBs are
        // held. With pfAlpha = 0.95 the score of a waiting connection grows ~20 times per TTI, so a weight of 20 is
        // worth about one TTI of waiting, 400 about two.
        double weight = 1;

        void normalize()
        {
            maxPermille = std::clamp(maxPermille, 0, 1000);
            minPermille = std::clamp(minPermille, 0, maxPermille);
            dedicatedPermille = std::clamp(dedicatedPermille, 0, minPermille);
        }
    };
    Ratios dl, ul;

    const Ratios& forDir(Direction dir) const { return dir == UL ? ul : dl; }

    // Same ratios in both directions, from E2SM-RC percent values
    static RrmPolicy fromPercent(int minPercent, int maxPercent, int dedicatedPercent)
    {
        RrmPolicy p;
        p.dl = {minPercent * 10, maxPercent * 10, dedicatedPercent * 10};
        p.dl.normalize();
        p.ul = p.dl;
        return p;
    }
};

// Per-DRB scheduling counters gathered by RicManagedScheduler, for offline analysis of how much
// the policy actually binds (see RicPolicySweepApp). Index 0 = DL, 1 = UL. The reader
// (RicPolicySweepApp) resets them every period.
struct RrmSchedStats {
    struct PerDir {
        unsigned long activeTtis = 0;     // TTIs in which this DRB competed for a quota
        unsigned long capReducedTtis = 0; // ... in which the cap lowered the quota below the fair one
        unsigned long capLimitedTtis = 0; // ... in which the cap lowered the quota AND the grant used all of it
        double sumShare = 0;              // sum of the fair share of availableBytes (mean = sumShare/activeTtis)
        double sumGrantedBytes = 0;
        double sumGrantedBlocks = 0;      // PRBs actually allocated to this DRB
        double sumBufferBytes = 0;        // queue seen by the scheduler (DL: MAC buffer, UL: BSR), summed over activeTtis
        double sumCqi = 0;                // mean wideband CQI of the UE in the TTI, summed over activeTtis
        double sumGuaranteedBytes = 0;    // part of sumGrantedBytes granted in the min/dedicated (guarantee) pass
        double sumBytesPerPrb = 0;        // bytes one PRB carries at the UE's current MCS (MCS efficiency)
        double sumHolDelay = 0;           // DL only: age (s) of the head-of-line packet in the MAC buffer
    };
    PerDir dir[2];
};

inline std::ostream& operator<<(std::ostream& os, const RrmPolicy::Ratios& r) {
    os << "min=" << r.minPermille << " max=" << r.maxPermille << " dedicated=" << r.dedicatedPermille << " (per mille)";
    return os;
}

inline std::ostream& operator<<(std::ostream& os, const RrmPolicy& p) {
    os << "DL[" << p.dl << "] UL[" << p.ul << "]";
    return os;
}

} // namespace simu5g

#endif
