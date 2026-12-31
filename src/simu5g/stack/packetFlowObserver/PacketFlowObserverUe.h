//
//                  Simu5G
//
// Copyright (C) 2019-2021 Giovanni Nardini, Giovanni Stea, Antonio Virdis et al. (University of Pisa)
// Copyright (C) 2022-2026 Giovanni Nardini, Giovanni Stea et al. (University of Pisa)
//
// This file is part of a software released under the license included in file
// "license.pdf". Please read LICENSE and README files before using it.
// The above files and the present reference are part of the software itself,
// and cannot be removed from it.
//

#ifndef _LTE_PacketFlowObserverUE_H_
#define _LTE_PacketFlowObserverUE_H_

#include "simu5g/common/LteCommon.h"
#include "PacketFlowObserverBase.h"

namespace simu5g {

using namespace omnetpp;

class LteRlcUmDataPdu;

/**
 * The UE-specific version of Packet Flow Manager.
 */
class PacketFlowObserverUe : public PacketFlowObserverBase
{
    /*
     * The node can have different active connections (DRB ID) at the same time, hence we need to
     * maintain the status for each of them.
     */
    struct StatusDescriptor {
        MacNodeId nodeId_; // destination node of this DRB ID
        std::map<unsigned int, PdcpStatus> pdcpStatus_; // a PDCP PDU can be fragmented into many RLC that could be sent and acknowledged at different times (this prevents early removal on acknowledgment)
        std::map<unsigned int, SequenceNumberSet> rlcPdusPerSdu_;  // for each RLC SDU, stores the RLC PDUs where the former was fragmented
        std::map<unsigned int, SequenceNumberSet> rlcSdusPerPdu_;  // for each RLC PDU, stores the included RLC SDUs
        std::map<unsigned int, SequenceNumberSet> macSdusPerPdu_;  // for each MAC PDU, stores the included MAC SDUs (should be a 1:1 association)
        std::vector<unsigned int> macPduPerProcess_;               // for each HARQ process, stores the included MAC PDU
    };

    typedef std::map<DrbKey, StatusDescriptor> ConnectionMap;
    ConnectionMap connectionMap_; // bearer (peer node + DRB ID) to the corresponding StatusDescriptor

    // GBR/non-GBR classification per local DRB id, pushed by BaseStationStatsCollector::
    // pushDrbGbrInfoToUe() (via UeStatsCollector::setDrbGbrMap()). Keyed by plain DrbId,
    // not DrbKey: DrbKey on this side is keyed by the remote eNB's MacNodeId (see
    // ctrlInfoToTxDrbKey/ctrlInfoToRxDrbKey), which does not match the eNB's own
    // drbQosMap_ (keyed by this UE's MacNodeId) -- DrbId alone is unambiguous since a
    // UE has a single serving cell at a time.
    std::map<DrbId, bool> drbGbrMap_;

    Delay pdcpDelayGbr_;
    Delay pdcpDelayNonGbr_;
    DiscardedPkts pktDiscardGbr_;
    DiscardedPkts pktDiscardNonGbr_;

    // Same measures per local DRB id (see drbGbrMap_ for why DrbId, not DrbKey);
    // parallel to the GBR/non-GBR ones above, reset independently.
    std::map<DrbId, Delay> pdcpDelayPerDrb_;
    std::map<DrbId, DiscardedPkts> pktDiscardPerDrb_;
    std::map<DrbId, unsigned long> pdbViolationsPerDrb_;
    std::map<DrbId, uint64_t> ulArrivedBytesPerDrb_;     // UL PDCP SDU bytes entering the UE PDCP
    std::map<DrbId, unsigned long> dlRxPktsPerDrb_;      // DL PDCP SDUs received at the UE PDCP

    // Packet delay budget (ms) per local DRB id, pushed like drbGbrMap_ (see setDrbDelayBudgetMap())
    std::map<DrbId, double> drbDelayBudgetMs_;

    bool isGbr(DrbId drbId) const
    {
        auto it = drbGbrMap_.find(drbId);
        return it != drbGbrMap_.end() && it->second;
    }

  protected:
    void initialize(int stage) override;
    // Records how many bookkeeping entries are still held at the end (leak diagnosis, see doc/fixes 2026-09-23)
    void finish() override;

    void initPdcpStatus(StatusDescriptor *desc, unsigned int pdcp, unsigned int sduHeaderSize, simtime_t& arrivalTime);
    void ensureMacPduMapping(MacNodeId peerId, const LteMacPdu *macPdu);
    // return true if a structure for this DRB ID is present
    bool hasDrbId(DrbKey drbKey) override;
    // initialize a new structure for this DRB ID
    void initDrbId(DrbKey drbKey, MacNodeId nodeId) override;
    // reset the structure for this DRB ID
    void clearDrbId(DrbKey drbKey) override;
    // reset structures for all connections
    void clearAllDrbIds() override;

  public:
    void insertPdcpSdu(inet::Packet *pdcpPkt) override;
    void receivedPdcpSdu(inet::Packet *pdcpPkt) override;  // counts DL SDUs received (dlRxPktsPerDrb_)
    void insertRlcPdu(DrbKey drbKey, const LteRlcUmDataPdu *rlcPdu, RlcBurstStatus status) override;
    void macPduArrived(MacNodeId peerId, const LteMacPdu *macPdu) override;
    void discardMacPdu(MacNodeId peerId, const LteMacPdu *macPdu) override;
    void discardRlcPdu(DrbKey drbKey, unsigned int rlcSno, bool fromMac = false) override;

    // Pushed by BaseStationStatsCollector::pushDrbGbrInfoToUe() via
    // UeStatsCollector::setDrbGbrMap(), on attach and on every handover.
    void setDrbGbrMap(const std::map<DrbId, bool>& m) { drbGbrMap_ = m; }

    DiscardedPkts getDiscardedPkt(bool gbr);

    // Per-DRB counterparts (UL, observed at the UE): delay in ms, discard rate in ppm; 0 with no samples.
    double getDelayStatsPerDrb(DrbId drbId);
    double getDiscardedPktPerDrb(DrbId drbId);
    unsigned long getDelayPktCountPerDrb(DrbId drbId);
    unsigned long getPdbViolationsPerDrb(DrbId drbId);
    unsigned long getUlArrivedPktsPerDrb(DrbId drbId);
    uint64_t getUlArrivedBytesPerDrb(DrbId drbId);
    unsigned long getDlRxPktsPerDrb(DrbId drbId);
    void resetStatsPerDrb(DrbId drbId);

    // Pushed by BaseStationStatsCollector::pushDrbGbrInfoToUe() together with setDrbGbrMap().
    void setDrbDelayBudgetMap(const std::map<DrbId, double>& m) { drbDelayBudgetMs_ = m; }
    double getDelayStats(bool gbr);
    void resetDelayCounter(bool gbr);
    void resetDiscardCounter() override;
    virtual void clearStats();
};

} //namespace

#endif
