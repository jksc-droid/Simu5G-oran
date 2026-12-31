//
//                  Simu5G
//
// See RicManagedScheduler.h.
//
#include "simu5g/stack/mac/scheduling_modules/RicManagedScheduler.h"
#include "simu5g/stack/mac/scheduler/LteSchedulerEnb.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace simu5g {

using namespace omnetpp;

// Copy of QoSAwareScheduler::prepareSchedule() (see RicManagedScheduler.h
// for why this can't instead be a small override calling into the base)
// with these changes: the CID served for each node takes the RRM policies
// into account, quotas are work-conserving (Phase 2), and RRM policies (RrmPolicy.h: dedicated/min/max, per
// mille of the cell's PRBs, per direction) are enforced -- see Phases 2-4. Phases 1 and
// 3, and the helpers they call (computeQosWeight(), getDrbQosForCid(),
// both inherited from QoSAwareScheduler), are unchanged.
const RrmPolicy *RicManagedScheduler::findPolicy(MacCid cid)
{
    if (rrmDrbPolicyMap_) {
        auto it = rrmDrbPolicyMap_->find(DrbKey(cid.getNodeId(), eNbScheduler_->mac_->lcidToDrbId(cid.getLcid())));
        if (it != rrmDrbPolicyMap_->end())
            return &it->second;
    }
    if (rrmPolicyMap_) {
        auto it = rrmPolicyMap_->find(cid.getNodeId());
        if (it != rrmPolicyMap_->end())
            return &it->second;
    }
    return nullptr;
}

void RicManagedScheduler::prepareSchedule()
{
    if (!drbQosMap_)
        throw cRuntimeError("RicManagedScheduler requires drbQosConfig but none was configured. "
                            "Set mac.drbQosConfig parameter.");

    EV << NOW << " RicManagedScheduler::prepareSchedule" << endl;

    grantedBytes_.clear();

    // UL min share: emulated configured grant. A UL CID only becomes schedulable when its BSR
    // arrives (SR -> grant -> BSR -> grant adds ~20 ms before any data grant), so a guarantee
    // could never act before that. For UEs whose policy has a UL min share and no pending BSR,
    // inject a virtual BSR worth that share so they get a grant this TTI anyway (the UE sends
    // whatever it has, or nothing). UL BSRs are per UE (lcid 0 = SHORT_BSR), see doc/fixes.
    if (direction_ == UL) {
        LteMacEnb *mac = eNbScheduler_->mac_;
        unsigned int numBands = mac->getCellInfo()->getNumBands();
        const UeSet& carrierUes = binder_->getCarrierUeSet(GHz(carrierFrequency_));
        auto inject = [&](MacNodeId node, const RrmPolicy& p) {
            int minPermille = p.ul.minPermille;
            if (minPermille <= 0 || carrierUes.find(node) == carrierUes.end())
                return;
            MacCid cid(node, SHORT_BSR);
            if (mac->getBufferOccupancy(cid, UL) > 0)
                return;
            unsigned int blocks = std::max(1u, (unsigned int)std::ceil(numBands * minPermille / 1000.0));
            unsigned int bytes = mac->getAmc()->computeBytesOnNRbs(node, Band(0), blocks, UL, carrierFrequency_);
            mac->injectVirtualBsr(cid, bytes);
            carrierActiveConnectionSet_.insert(cid);
        };
        if (rrmDrbPolicyMap_)
            for (const auto& [key, p] : *rrmDrbPolicyMap_)
                inject(key.getNodeId(), p);
        if (rrmPolicyMap_)
            for (const auto& [node, p] : *rrmPolicyMap_)
                inject(node, p);
    }

    activeConnectionTempSet_ = *activeConnectionSet_;

    if (pfMode_) {
        preparePfSchedule();
        return;
    }

    // --- Phase 1: Score all eligible CIDs (unchanged from QoSAwareScheduler) ---

    struct CidInfo { double score; unsigned int availableBytes; unsigned int availableBlocks; double cqi; unsigned int bufferBytes; };
    std::map<MacCid, CidInfo> cidInfo;

    for (const auto& cid : carrierActiveConnectionSet_) {
        MacNodeId nodeId = cid.getNodeId();
        grantedBytes_[cid] = 0;

        if (nodeId == NODEID_NONE || !binder_->nodeExists(nodeId)) {
            activeConnectionSet_->erase(cid);
            activeConnectionTempSet_.erase(cid);
            carrierActiveConnectionSet_.erase(cid);
            continue;
        }

        Direction dir = (direction_ == UL)
                        ? ((cid.getLcid() == D2D_SHORT_BSR) ? D2D
                          : (cid.getLcid() == D2D_MULTI_SHORT_BSR) ? D2D_MULTI
                          : UL)
                        : DL;

        if (dir != UL && dir != DL) continue;

        const UserTxParams& info = eNbScheduler_->mac_->getAmc()->computeTxParams(nodeId, dir, carrierFrequency_);
        if (info.readCqiVector().empty() || info.readBands().empty()) continue;
        if (eNbScheduler_->allocatedCws(nodeId) == info.getLayers().size()) continue;

        bool cqiNull = std::any_of(info.readCqiVector().begin(), info.readCqiVector().end(), [](int cqi) { return cqi == 0; });
        if (cqiNull) continue;

        unsigned int availableBlocks = 0, availableBytes = 0;
        for (auto antenna : info.readAntennaSet()) {
            for (auto band : info.readBands()) {
                unsigned int blocks = eNbScheduler_->readAvailableRbs(nodeId, antenna, band);
                availableBlocks += blocks;
                availableBytes += eNbScheduler_->mac_->getAmc()->computeBytesOnNRbs(nodeId, band, blocks, dir, carrierFrequency_);
            }
        }

        const DrbQosEntry* qos = getDrbQosForCid(cid);
        double qosWeight = qos ? computeQosWeight(*qos) : 1.0;

        if (!pfRate_.count(cid)) pfRate_[cid] = 0;

        double s = 0.0;
        if (pfRate_[cid] < scoreEpsilon_)
            s = qosWeight / scoreEpsilon_;
        else if (availableBlocks > 0)
            s = qosWeight * (static_cast<double>(availableBytes) / availableBlocks / pfRate_[cid]);
        else
            s = 0.0;

        double meanCqi = 0;
        for (auto cqi : info.readCqiVector())
            meanCqi += cqi;
        meanCqi /= info.readCqiVector().size();
        unsigned int bufferBytes = eNbScheduler_->mac_->getBufferOccupancy(cid, dir);

        cidInfo[cid] = {s, availableBytes, availableBlocks, meanCqi, bufferBytes};
    }

    // --- Policy accounting (RrmPolicy.h) ---
    // Shares are per mille of the cell's PRBs. The PRBs free at the start of this TTI's scheduling
    // (the largest per-node availableBlocks) are the base; a CID's share in PRBs is converted to a
    // byte limit with its own bytes-per-PRB (availableBytes/availableBlocks, i.e. its current MCS).
    // Accounting is per policy (a UE-wide policy is shared by all of that UE's DRBs).
    const int d = (direction_ == UL) ? 1 : 0;
    unsigned int cellBlocks = 0;
    for (const auto& [cid, info] : cidInfo)
        cellBlocks = std::max(cellBlocks, info.availableBlocks);
    auto permilleBlocks = [&](int permille) { return cellBlocks * permille / 1000.0; };
    auto bytesPerBlock = [&](const CidInfo& info) {
        return info.availableBlocks ? static_cast<double>(info.availableBytes) / info.availableBlocks : 0.0;
    };
    std::map<const RrmPolicy *, double> policyBlocks;  // PRBs granted this TTI per policy
    std::map<MacCid, unsigned int> totalGranted;        // bytes granted this TTI per CID (all passes)
    double usedBlocks = 0;                              // PRBs granted this TTI, all CIDs

    auto statsFor = [&](MacCid cid) -> RrmSchedStats::PerDir& {
        return (*rrmSchedStats_)[DrbKey(cid.getNodeId(), eNbScheduler_->mac_->lcidToDrbId(cid.getLcid()))].dir[d];
    };

    // Grants up to limitBytes to cid and does all the bookkeeping. Returns false if the scheduler
    // must stop (no more resources).
    auto grant = [&](MacCid cid, unsigned int limitBytes, bool guaranteePass) -> bool {
        if (limitBytes == 0)
            return true;
        bool terminate = false, active = true, eligible = true;
        unsigned int granted = requestGrant(cid, limitBytes, terminate, active, eligible);
        unsigned int blocks = eNbScheduler_->lastGrantBlocks_;
        grantedBytes_[cid] += granted;
        totalGranted[cid] += granted;
        usedBlocks += blocks;
        if (const RrmPolicy *policy = findPolicy(cid))
            policyBlocks[policy] += blocks;
        if (rrmSchedStats_) {
            auto& st = statsFor(cid);
            st.sumGrantedBytes += granted;
            st.sumGrantedBlocks += blocks;
            if (guaranteePass)
                st.sumGuaranteedBytes += granted;
        }
        EV << NOW << " RicManagedScheduler::Grant" << (guaranteePass ? "(guarantee)" : "") << " cid=" << cid
           << " limit=" << limitBytes << " granted=" << granted << "B blocks=" << blocks << endl;
        if (!active) {
            activeConnectionTempSet_.erase(cid);
            carrierActiveConnectionSet_.erase(cid);
        }
        return !terminate;
    };

    // PRBs a policy may still take this TTI under its max cap
    auto maxLeft = [&](const RrmPolicy *policy) {
        return policy ? permilleBlocks(policy->forDir(direction_).maxPermille) - policyBlocks[policy] : 1e9;
    };

    // --- Phase 2: Proportional-fair quota for every CID (one per DRB), capped by the policy's max,
    //     by water-filling: a CID whose demand (backlog + the headers scheduleGrant() adds, or its
    //     max cap if lower) is below its score-proportional share of the cell gets just that, and
    //     the rest is shared again by score among the CIDs still wanting more, until it settles.
    //     QoSAwareScheduler's plain score/totalScore quotas are not work-conserving: a CID with
    //     little backlog leaves part of its share unused and, since each CID is granted once per
    //     TTI, nobody else can take it -- backlogged CIDs stayed at their share while ~20% of the
    //     PRBs went idle (doc/fixes/2026-09-29-*). Shares are fractions of each CID's
    //     availableBytes, i.e. of the cell's PRBs at its own MCS.

    //     Only one CID per UE can be granted in a TTI (scheduleGrant() refuses a second one, see
    //     Phase 3), so the cell is shared among one CID per UE: a quota for the UE's other CIDs
    //     could not be used by them nor by anybody else. The CID chosen is the one Phases 3-4 would
    //     reach first: those with a min/dedicated share before the others, then by score.

    std::map<MacNodeId, MacCid> servedCidOfNode;
    auto hasGuarantee = [&](MacCid cid) {
        const RrmPolicy *policy = findPolicy(cid);
        return policy && std::max(policy->forDir(direction_).minPermille, policy->forDir(direction_).dedicatedPermille) > 0;
    };
    for (const auto& [cid, info] : cidInfo) {
        if (maxLeft(findPolicy(cid)) * bytesPerBlock(info) < 1)
            continue; // its max cap leaves it nothing: do not let it block the UE's other CIDs
        auto [it, isNew] = servedCidOfNode.insert({cid.getNodeId(), cid});
        if (!isNew && std::make_pair(hasGuarantee(cid), info.score) > std::make_pair(hasGuarantee(it->second), cidInfo[it->second].score))
            it->second = cid;
    }
    auto isServed = [&](MacCid cid) {
        auto it = servedCidOfNode.find(cid.getNodeId());
        return it != servedCidOfNode.end() && it->second == cid;
    };

    double totalScore = 0;
    for (const auto& [cid, info] : cidInfo)
        if (isServed(cid))
            totalScore += info.score;
    auto weight = [&](const CidInfo& info) { return (totalScore > scoreEpsilon_) ? info.score : 1.0; };

    std::map<MacCid, double> demand, capBytes; // bytes
    for (const auto& [cid, info] : cidInfo) {
        demand[cid] = info.bufferBytes + MAC_HEADER + RLC_HEADER_UM;
        const RrmPolicy *policy = findPolicy(cid);
        capBytes[cid] = (policy && policy->forDir(direction_).maxPermille < 1000)
            ? permilleBlocks(policy->forDir(direction_).maxPermille) * bytesPerBlock(info)
            : std::numeric_limits<double>::infinity();
    }

    std::map<MacCid, double> shareOf;
    std::set<MacCid> open; // CIDs still wanting more than their share
    for (const auto& [cid, info] : cidInfo)
        if (info.availableBytes > 0 && isServed(cid))
            open.insert(cid);
        else
            shareOf[cid] = 0;
    double remaining = 1.0;
    for (bool settled = false; !settled && !open.empty();) {
        settled = true;
        double openWeight = 0;
        for (MacCid cid : open)
            openWeight += weight(cidInfo[cid]);
        for (auto it = open.begin(); it != open.end();) {
            const CidInfo& info = cidInfo[*it];
            double need = std::min(demand[*it], capBytes[*it]) / info.availableBytes;
            if (need <= remaining * weight(info) / openWeight) {
                shareOf[*it] = need;
                remaining -= need;
                settled = false;
                it = open.erase(it);
            }
            else
                ++it;
        }
        if (settled) {
            for (MacCid cid : open)
                shareOf[cid] = remaining * weight(cidInfo[cid]) / openWeight;
        }
    }

    std::map<MacCid, unsigned int> grantQuota;
    std::set<MacCid> capReduced; // CIDs whose quota the max cap lowered (for rrmSchedStats_)
    for (const auto& [cid, info] : cidInfo) {
        double share = shareOf[cid];
        unsigned int quota = std::max(1u, static_cast<unsigned int>(info.availableBytes * share));

        if (isServed(cid) && capBytes[cid] < demand[cid] && quota >= static_cast<unsigned int>(capBytes[cid])) {
            EV << NOW << " RicManagedScheduler::RIC cap cid=" << cid << " max="
               << findPolicy(cid)->forDir(direction_).maxPermille << " per mille, quota " << quota << "B" << endl;
            capReduced.insert(cid);
        }

        if (rrmSchedStats_) {
            auto& st = statsFor(cid);
            st.activeTtis++;
            st.sumShare += share;
            st.sumCqi += info.cqi;
            st.sumBufferBytes += info.bufferBytes;
            st.sumBytesPerPrb += bytesPerBlock(info);
            if (direction_ == DL) {
                simtime_t hol = eNbScheduler_->mac_->getHolTimestamp(cid);
                if (hol > 0)
                    st.sumHolDelay += (NOW - hol).dbl();
            }
            if (capReduced.count(cid))
                st.capReducedTtis++;
        }

        grantQuota[cid] = quota;
        EV << NOW << " RicManagedScheduler::Quota cid=" << cid
           << " score=" << info.score << " share=" << share
           << " quota=" << grantQuota[cid] << "B" << endl;
    }

    // Score order, shared by Phases 3 and 4 (same tie-breaking jitter as QoSAwareScheduler)
    std::vector<std::pair<double, MacCid>> order;
    for (const auto& [cid, info] : cidInfo)
        if (isServed(cid))
            order.push_back({info.score + uniform(getEnvir()->getRNG(0), -scoreEpsilon_ / 2.0, scoreEpsilon_ / 2.0), cid});
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

    // --- Phase 3: Guarantee pass -- CIDs whose policy has a min/dedicated share are granted first,
    //     up to the larger of that share and their fair quota (capped by max). Each CID is granted
    //     ONCE per TTI: a second scheduleGrant() for the same UE in the same TTI gets nothing (its
    //     codeword is already allocated), so a small guarantee grant followed by a separate
    //     proportional one would have replaced, not topped up, the fair grant.

    bool go = true;
    std::set<MacCid> guaranteedCids;
    for (const auto& [score, cid] : order) {
        const RrmPolicy *policy = findPolicy(cid);
        if (!policy)
            continue;
        const auto& r = policy->forDir(direction_);
        int guaranteed = std::max(r.minPermille, r.dedicatedPermille);
        if (guaranteed == 0)
            continue;
        const CidInfo& info = cidInfo[cid];
        double bpb = bytesPerBlock(info);
        double limit = std::max((permilleBlocks(guaranteed) - policyBlocks[policy]) * bpb, (double)grantQuota[cid]);
        limit = std::min(limit, maxLeft(policy) * bpb);
        if (limit < 1)
            continue;
        guaranteedCids.insert(cid);
        if (!(go = grant(cid, static_cast<unsigned int>(limit), true)))
            break;
    }

    // Dedicated PRBs a policy did not use stay reserved: keep them out of the proportional pass.
    // Covers policies whose DRB/UE is idle this TTI too (not in cidInfo).
    double reservedBlocks = 0;
    auto reserve = [&](const RrmPolicy& p) {
        int ded = p.forDir(direction_).dedicatedPermille;
        if (ded > 0)
            reservedBlocks += std::max(0.0, permilleBlocks(ded) - policyBlocks[&p]);
    };
    if (rrmDrbPolicyMap_)
        for (const auto& [key, p] : *rrmDrbPolicyMap_)
            reserve(p);
    if (rrmPolicyMap_)
        for (const auto& [node, p] : *rrmPolicyMap_)
            reserve(p);

    // --- Phase 4: Proportional pass in score order for the remaining CIDs, capped to each CID's
    //     quota, to the policy's max and to the unreserved PRBs left ---

    for (const auto& [score, cid] : order) {
        if (!go)
            break;
        if (guaranteedCids.count(cid))
            continue; // already granted (once per TTI) in Phase 3
        double freeBlocks = cellBlocks - usedBlocks - reservedBlocks;
        if (freeBlocks <= 0)
            break;
        const CidInfo& info = cidInfo[cid];
        double bpb = bytesPerBlock(info);
        unsigned int quota = grantQuota[cid];
        double limit = (totalGranted[cid] >= quota) ? 0 : quota - totalGranted[cid];
        limit = std::min(limit, freeBlocks * bpb);
        limit = std::min(limit, maxLeft(findPolicy(cid)) * bpb);
        if (limit < 1)
            continue;
        go = grant(cid, static_cast<unsigned int>(limit), false);
    }

    if (rrmSchedStats_)
        for (MacCid cid : capReduced)
            if (totalGranted[cid] >= grantQuota[cid])
                statsFor(cid).capLimitedTtis++;
}

// ricSharingMode = "PF". Same scores (random tie-breaking included), order and grants as LtePf::prepareSchedule(), so
// that without policies the outcome is that of the PF discipline; keep the two in sync. Policies only add limits:
//  - a connection may take every free PRB except those reserved for others: the min share of connections still to
//    be served in this TTI (no more than their backlog needs) and unused dedicated shares;
//  - its own max share caps it;
//  - a UE gets one grant per TTI: if some of its backlogged connections have a min/dedicated share, the best
//    scored of these is the one served.
// Shares are rounded down to whole PRBs (a max share above 0 is at least 1 PRB).
void RicManagedScheduler::preparePfSchedule()
{
    typedef SortedDesc<MacCid, double> ScoreDesc;
    struct CidInfo { double score; double bytesPerBlock; unsigned int bufferBytes; };
    std::priority_queue<ScoreDesc> score;
    std::map<MacCid, CidInfo> cidInfo;
    unsigned int cellBlocks = 0; // PRBs free at the start of this TTI's scheduling: the base of the shares
    LteMacEnb *mac = eNbScheduler_->mac_;

    auto statsFor = [&](MacCid cid) -> RrmSchedStats::PerDir& {
        return (*rrmSchedStats_)[DrbKey(cid.getNodeId(), mac->lcidToDrbId(cid.getLcid()))].dir[direction_ == UL ? 1 : 0];
    };

    for (const auto& cid : carrierActiveConnectionSet_) {
        MacNodeId nodeId = cid.getNodeId();
        grantedBytes_[cid] = 0;

        if (nodeId == NODEID_NONE || !binder_->nodeExists(nodeId)) {
            activeConnectionSet_->erase(cid);
            activeConnectionTempSet_.erase(cid);
            carrierActiveConnectionSet_.erase(cid);
            continue;
        }

        Direction dir = (direction_ == UL)
                        ? ((cid.getLcid() == D2D_SHORT_BSR) ? D2D : (cid.getLcid() == D2D_MULTI_SHORT_BSR) ? D2D_MULTI : UL)
                        : DL;
        const UserTxParams& info = mac->getAmc()->computeTxParams(nodeId, dir, carrierFrequency_);
        unsigned int codeword = info.getLayers().size();
        if (eNbScheduler_->allocatedCws(nodeId) == codeword)
            continue;
        bool cqiNull = false;
        for (unsigned int i = 0; i < codeword; i++)
            if (info.readCqiVector()[i] == 0)
                cqiNull = true;
        if (cqiNull)
            continue;

        unsigned int availableBlocks = 0, availableBytes = 0;
        const std::set<Band>& bands = info.readBands();
        auto it = bands.begin(); // as in LtePf: only the first antenna counts
        for (auto antenna : info.readAntennaSet()) {
            for ( ; it != bands.end(); ++it) {
                unsigned int blocks = eNbScheduler_->readAvailableRbs(nodeId, antenna, *it);
                availableBlocks += blocks;
                availableBytes += mac->getAmc()->computeBytesOnNRbs(nodeId, *it, blocks, dir, carrierFrequency_);
            }
        }

        double s = 0.0;
        if (pfRate_.find(cid) == pfRate_.end())
            pfRate_[cid] = 0;
        if (pfRate_[cid] < scoreEpsilon_)
            s = 1.0 / scoreEpsilon_;
        else if (availableBlocks > 0)
            s = ((availableBytes / availableBlocks) / pfRate_[cid]) + uniform(getEnvir()->getRNG(0), -scoreEpsilon_ / 2.0, scoreEpsilon_ / 2.0);
        if (const RrmPolicy *policy = findPolicy(cid); policy && policy->forDir(direction_).weight != 1)
            s *= policy->forDir(direction_).weight;
        score.push(ScoreDesc(cid, s));

        cellBlocks = std::max(cellBlocks, availableBlocks);
        double bytesPerBlock = availableBlocks ? (double)availableBytes / availableBlocks : 0.0;
        unsigned int bufferBytes = (dir == DL || dir == UL) ? mac->getBufferOccupancy(cid, dir) : 0;
        cidInfo[cid] = {s, bytesPerBlock, bufferBytes};

        if (rrmSchedStats_) {
            auto& st = statsFor(cid);
            st.activeTtis++;
            double cqi = 0;
            for (auto q : info.readCqiVector())
                cqi += q;
            st.sumCqi += info.readCqiVector().empty() ? 0 : cqi / info.readCqiVector().size();
            st.sumBufferBytes += bufferBytes;
            st.sumBytesPerPrb += bytesPerBlock;
            if (direction_ == DL) {
                simtime_t hol = mac->getHolTimestamp(cid);
                if (hol > 0)
                    st.sumHolDelay += (NOW - hol).dbl();
            }
        }
    }

    // --- Policies ---
    auto wholeBlocks = [&](int permille) { return (int)((long)cellBlocks * permille / 1000); };
    auto demandBlocks = [&](const CidInfo& info) {
        return info.bytesPerBlock > 0 ? (int)std::ceil((info.bufferBytes + MAC_HEADER + RLC_HEADER_UM) / info.bytesPerBlock) : 0;
    };
    auto maxBlocks = [&](const RrmPolicy *policy) { // PRBs, or -1 if not capped
        int permille = policy ? policy->forDir(direction_).maxPermille : 1000;
        return permille >= 1000 ? -1 : permille <= 0 ? 0 : std::max(1, wholeBlocks(permille));
    };

    std::map<MacNodeId, MacCid> guaranteedCidOfNode; // the connection to serve, for UEs with a min/dedicated share in use
    for (const auto& [cid, info] : cidInfo) {
        const RrmPolicy *policy = findPolicy(cid);
        if (!policy || std::max(policy->forDir(direction_).minPermille, policy->forDir(direction_).dedicatedPermille) <= 0
                || maxBlocks(policy) == 0 || info.bufferBytes == 0)
            continue;
        auto [it, isNew] = guaranteedCidOfNode.insert({cid.getNodeId(), cid});
        if (!isNew && info.score > cidInfo[it->second].score)
            it->second = cid;
    }

    std::map<const RrmPolicy *, int> reservedBlocks; // PRBs still held for each policy
    auto reserveDedicated = [&](const RrmPolicy& p) {
        int blocks = wholeBlocks(p.forDir(direction_).dedicatedPermille);
        if (blocks > 0)
            reservedBlocks[&p] = blocks;
    };
    if (rrmDrbPolicyMap_)
        for (const auto& [key, p] : *rrmDrbPolicyMap_)
            reserveDedicated(p);
    if (rrmPolicyMap_)
        for (const auto& [node, p] : *rrmPolicyMap_)
            reserveDedicated(p);
    for (const auto& [node, cid] : guaranteedCidOfNode) {
        const RrmPolicy *policy = findPolicy(cid);
        int blocks = std::min(wholeBlocks(policy->forDir(direction_).minPermille), demandBlocks(cidInfo[cid]));
        int cap = maxBlocks(policy);
        if (cap >= 0)
            blocks = std::min(blocks, cap);
        if (blocks > 0)
            reservedBlocks[policy] = std::max(reservedBlocks[policy], blocks);
    }

    // --- Grants, in score order ---
    int usedBlocks = 0;
    std::map<const RrmPolicy *, int> policyBlocks; // PRBs granted in this TTI (a UE-wide policy is shared by the UE's DRBs)
    // Once a connection had its turn, its min share is settled; what is left of a dedicated share stays unused
    auto settle = [&](const RrmPolicy *policy) {
        if (!policy)
            return;
        int left = wholeBlocks(policy->forDir(direction_).dedicatedPermille) - policyBlocks[policy];
        if (left > 0)
            reservedBlocks[policy] = left;
        else
            reservedBlocks.erase(policy);
    };
    while (!score.empty()) {
        MacCid cid = score.top().x_;
        const CidInfo& info = cidInfo[cid];
        const RrmPolicy *policy = findPolicy(cid);

        auto served = guaranteedCidOfNode.find(cid.getNodeId());
        if (served != guaranteedCidOfNode.end() && served->second != cid) {
            score.pop();
            continue;
        }

        int heldForOthers = 0;
        for (const auto& [p, blocks] : reservedBlocks)
            if (p != policy)
                heldForOthers += blocks;
        int cap = maxBlocks(policy);
        unsigned int limitBytes = 4294967295U;
        bool capped = false;
        if (heldForOthers > 0 || cap >= 0) {
            int limitBlocks = (int)cellBlocks - usedBlocks - heldForOthers;
            if (cap >= 0 && cap - policyBlocks[policy] < limitBlocks) {
                limitBlocks = cap - policyBlocks[policy];
                capped = limitBlocks < demandBlocks(info);
            }
            limitBytes = limitBlocks > 0 ? (unsigned int)(limitBlocks * info.bytesPerBlock) : 0;
        }
        if (capped && rrmSchedStats_) {
            statsFor(cid).capReducedTtis++;
            statsFor(cid).capLimitedTtis++;
        }
        if (limitBytes == 0) {
            settle(policy);
            score.pop();
            continue;
        }

        bool terminate = false, active = true, eligible = true;
        unsigned int granted = requestGrant(cid, limitBytes, terminate, active, eligible);
        int blocks = granted > 0 ? eNbScheduler_->lastGrantBlocks_ : 0;
        grantedBytes_[cid] += granted;
        usedBlocks += blocks;
        EV << NOW << " RicManagedScheduler::Grant(PF) cid=" << cid << " score=" << info.score << " limit=" << limitBytes
           << " held=" << heldForOthers << " granted=" << granted << "B blocks=" << blocks << endl;

        if (granted > 0) {
            int reservedHere = 0;
            if (policy) {
                policyBlocks[policy] += blocks;
                const auto& r = policy->forDir(direction_);
                reservedHere = wholeBlocks(std::max(r.minPermille, r.dedicatedPermille));
            }
            if (rrmSchedStats_) {
                auto& st = statsFor(cid);
                st.sumGrantedBytes += granted;
                st.sumGrantedBlocks += blocks;
                st.sumGuaranteedBytes += std::min(granted, (unsigned int)(reservedHere * info.bytesPerBlock));
                if (cellBlocks > 0)
                    st.sumShare += (double)blocks / cellBlocks;
            }
        }

        settle(policy);
        if (terminate)
            break;
        if (!active || !eligible || limitBytes != 4294967295U)
            score.pop();
        if (!active) {
            activeConnectionTempSet_.erase(cid);
            carrierActiveConnectionSet_.erase(cid);
        }
    }
}

void RicManagedScheduler::commitSchedule()
{
    if (!pfMode_) {
        QoSAwareScheduler::commitSchedule();
        return;
    }
    // As LtePf::commitSchedule(): rates are per PRB of the cell
    unsigned int total = eNbScheduler_->resourceBlocks_;
    for (const auto& [cid, granted] : grantedBytes_) {
        double shortTermRate = total > 0 ? double(granted) / double(total) : 0.0;
        double& longTermRate = pfRate_[cid];
        longTermRate = (1.0 - pfAlpha_) * longTermRate + pfAlpha_ * shortTermRate;
    }
    *activeConnectionSet_ = activeConnectionTempSet_;
}

} // namespace simu5g
