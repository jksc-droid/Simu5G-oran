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

#ifndef _LTE_PacketFlowObserverENB_H_
#define _LTE_PacketFlowObserverENB_H_

#include <inet/common/ModuleRefByPar.h>

#include "simu5g/common/LteCommon.h"
#include "simu5g/mec/utils/MecCommon.h"
#include "simu5g/stack/mac/LteMacEnb.h"

#include "PacketFlowObserverBase.h"
#include "simu5g/stack/packetFlowObserver/PacketFlowObserverBase.h"

namespace simu5g {

using namespace omnetpp;

class LteRlcUmDataPdu;

/**
 * The eNB-specific version of PacketFlowObserver.
 */
class PacketFlowObserverEnb : public PacketFlowObserverBase
{
  protected:

    struct Grant {
        unsigned int grantId;
        simtime_t sendTimestamp;
    };

    struct BurstStatus {
        std::map<unsigned int, unsigned int> rlcPdu; // RLC PDU of the burst and the relative RLC SDU size
        simtime_t startBurstTransmission; // moment of the first transmission of the burst
        unsigned int burstSize; // PDCP SDU size of the burst
        bool isCompleted;
        bool gbr = false; // whether the DRB this burst belongs to is GBR (set when the burst starts)
        DrbKey drbKey; // DRB this burst belongs to (set when the burst starts), for the per-DRB accumulators
    };

    struct PacketLoss {
        int lastPdpcSno;
        int totalLossPdcp;
        unsigned int totalPdcpArrived;
        unsigned int totalPdcpSno;

        void clear()
        {
            lastPdpcSno = 0;
            totalLossPdcp = 0;
            totalPdcpArrived = 0;
            totalPdcpSno = 0;
        }

        // resets the counters at the end of each period, i.e., lastPdcpSno remains
        void reset()
        {
            totalLossPdcp = 0;
            totalPdcpArrived = 0;
            totalPdcpSno = 0;
        }
    };

    /*
     * The node can have different active connections (DRB ID) at the same time, hence we need to
     * maintain the status for each of them
     */
    struct StatusDescriptor {
        MacNodeId nodeId_; // destination node of this DRB ID
        bool burstState_; // control variable that controls one burst active at a time
        BurstId burstId_; // separates the bursts
        std::map<unsigned int, PdcpStatus> pdcpStatus_; // a PDCP PDU can be fragmented into many RLC PDUs that could be sent and acknowledged at different times (this prevents early removal on acknowledgment)
        std::map<BurstId, BurstStatus> burstStatus_; // for each burst, stores relative information
        std::map<unsigned int, SequenceNumberSet> rlcPdusPerSdu_;  // for each RLC SDU, stores the RLC PDUs where the former was fragmented
        std::map<unsigned int, SequenceNumberSet> rlcSdusPerPdu_;  // for each RLC PDU, stores the included RLC SDUs
        std::map<unsigned int, SequenceNumberSet> macSdusPerPdu_;  // for each MAC PDU, stores the included MAC SDUs (should be a 1:1 association)
    };

    typedef  std::map<DrbKey, StatusDescriptor> ConnectionMap;
    ConnectionMap connectionMap_; // bearer (peer node + DRB ID) to the corresponding StatusDescriptor

    std::map<MacNodeId, Delay> ULPktDelay_;
    std::map<MacNodeId, std::vector<Grant>> ulGrants_;
    // UL grants older than this that never got a MAC PDU are dropped (see grantSent())
    const simtime_t ulGrantTimeout_ = 0.1;
    std::map<MacNodeId, PacketLoss> packetLossRate_;

    // Per-UE accumulators, keyed by (NodeId, gbr): "gbr" selects the bucket for
    // traffic whose DRB is configured as GBR (DrbQosEntry::gbr) vs. everything else.
    std::map<std::pair<MacNodeId, bool>, Delay> pdcpDelay_; // sums all the delay times of a destination NodeId (UE) and the corresponding counter
    std::map<std::pair<MacNodeId, bool>, Throughput> pdcpThroughput_; // sums all the bytes sent by a destination NodeId (UE) and the corresponding time elapsed
    std::map<std::pair<MacNodeId, bool>, DiscardedPkts> pktDiscardCounterPerUe_; // discard counter per NodeId (UE)
    std::map<std::pair<MacNodeId, bool>, DataVolume> sduDataVolume_;
    // Same measures as above, but per DRB (UE + DRB id) instead of per (UE, GBR bucket), so a
    // UE with several DRBs of the same class can be observed DRB by DRB. Kept as parallel
    // accumulators (the bucket ones above are untouched); reset independently by whoever reads them.
    std::map<DrbKey, Delay> pdcpDelayPerDrb_;
    std::map<DrbKey, Throughput> pdcpThroughputPerDrb_;
    std::map<DrbKey, DiscardedPkts> pktDiscardPerDrb_;
    std::map<DrbKey, DataVolume> sduDataVolumePerDrb_;
    std::map<DrbKey, unsigned long> pdbViolationsPerDrb_; // delivered PDCP SDUs whose delay exceeded the DRB's delayBudget
    // Delay variation of delivered PDCP SDUs per DRB, sampled with the delay above: IPDV jitter
    // (RFC 3550 style, mean |d_i - d_i-1| between consecutive SDUs of the DRB) and max delay. The
    // last delay is kept across resets so the first difference of a period spans the boundary.
    struct DelayVariation { double sumAbsDiffMs = 0; unsigned long nDiff = 0; double maxMs = 0; };
    std::map<DrbKey, DelayVariation> delayVariationPerDrb_;
    std::map<DrbKey, double> lastDelayMsPerDrb_;
    // Bytes of PDCP SDUs fully delivered (same point where the delay is sampled). The burst-based
    // throughput above needs the rlcPduCreated signal, which only the LTE RLC UM emits -- with NR
    // RLC (NR-SO) there are never bursts, so pdcpThroughputPerDrb_ stays empty.
    std::map<DrbKey, uint64_t> deliveredBytesPerDrb_;
    // UL PDCP SDUs received from the UE (receiver side of UL), for the UL packet loss rate
    std::map<DrbKey, unsigned long> ulRxPktsPerDrb_;
    short int harqProcesses_; // number of HARQ processes

    // MAC of the owning eNB, used to classify a DRB as GBR/non-GBR (DrbQosEntry::gbr)
    inet::ModuleRefByPar<LteMacEnb> mac_;

    // True iff drbKey's DRB is configured as GBR; false for non-GBR or when the DRB
    // has no QoS config at all (drbQosConfig absent -- everything is non-GBR then)
    bool isGbr(DrbKey drbKey) const;

    // debug variable that calculates DL delay of a UE (with id 2053)
    // used to evaluate the delay with respect to the one reported by Simu5G
    cOutVector timesUe_;

  protected:
    void initialize(int stage) override;
    // Records how many bookkeeping entries are still held at the end (leak diagnosis, see doc/fixes 2026-09-23)
    void finish() override;

    /*
     * This method checks if a PDCP PDU of a DRB ID is part of a burst of data.
     * In a positive case, according to the ack boolean its size is counted in the
     * total of the burst size.
     * It is called by macPduArrived (ack true) and rlcPduDiscarded (ack false)
     * @param desc DRB ID descriptor
     * @param rlcSno RLC sequence number
     * @bool ack PDCP acknowledgment flag
     */
    void removePdcpBurstRLC(StatusDescriptor *desc, unsigned int rlcSno, bool ack);
    void ensureMacPduMapping(MacNodeId peerId, const LteMacPdu *macPdu);

    /*
     * This method creates a pdcpStatus structure when a PDCP SDU arrives at the PDCP layer.
     */
    void initPdcpStatus(StatusDescriptor *desc, unsigned int pdcp, unsigned int sduHeaderSize, simtime_t arrivalTime);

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
    void receivedPdcpSdu(inet::Packet *pdcpPkt) override;
    void insertRlcPdu(DrbKey drbKey, const LteRlcUmDataPdu *rlcPdu, RlcBurstStatus status) override;
    void macPduArrived(MacNodeId peerId, const LteMacPdu *macPdu) override;
    void ulMacPduArrived(MacNodeId nodeId, unsigned int grantId) override;
    void discardMacPdu(MacNodeId peerId, const LteMacPdu *macPdu) override;
    void discardRlcPdu(DrbKey drbKey, unsigned int rlcSno, bool fromMac = false) override;
    void grantSent(MacNodeId nodeId, unsigned int grantId) override;

    /**
     * Deletes all the DRB ID structures related to the UE. Called upon handover.
     */
    virtual void deleteUe(MacNodeId id);

    // Per-UE statistics. Every method below takes a "gbr" flag selecting which
    // bucket (GBR/non-GBR DRBs of that UE) to read or write; see isGbr()/pdcpDelay_.

    virtual uint64_t getDataVolume(MacNodeId nodeId, Direction dir, bool gbr);
    virtual void resetDataVolume(MacNodeId nodeId, Direction dir, bool gbr);
    virtual void resetDataVolume(MacNodeId nodeId, bool gbr);

    virtual double getPdpcLossRate();
    virtual double getPdpcLossRatePerUe(MacNodeId id);
    virtual void resetPdpcLossRates();
    virtual void resetPdpcLossRatePerUe(MacNodeId id);

    virtual double getDiscardedPktPerUe(MacNodeId id, bool gbr);
    // raw {discarded,total} counters for the given UE/bucket, used to aggregate
    // cell-level PDR (see BaseStationStatsCollector::add_{dl,ul}_{gbr,nongbr}_pdr_cell)
    virtual DiscardedPkts getDiscardedPktPerUeRaw(MacNodeId id, bool gbr);
    virtual double getDiscardedPkt();
    virtual void resetDiscardCounterPerUe(MacNodeId id, bool gbr);

    virtual double getDelayStatsPerUe(MacNodeId id, bool gbr);

    // Per-DRB counterparts of the getters/resets of this class (same units: ms, ppm, B/s, bits).
    // A DRB with no samples yet reads as 0.
    virtual double getDelayStatsPerDrb(DrbKey drbKey);
    virtual double getThroughputStatsPerDrb(DrbKey drbKey);
    virtual double getDiscardedPktPerDrb(DrbKey drbKey);
    virtual uint64_t getDataVolumePerDrb(DrbKey drbKey, Direction dir);
    virtual unsigned long getDelayPktCountPerDrb(DrbKey drbKey);  // PDCP SDUs delivered (delay samples)
    virtual unsigned long getPdbViolationsPerDrb(DrbKey drbKey);
    virtual double getJitterPerDrb(DrbKey drbKey);    // ms, NaN if fewer than 2 delay samples
    virtual double getMaxDelayPerDrb(DrbKey drbKey);  // ms, NaN if no delay sample
    virtual uint64_t getDeliveredBytesPerDrb(DrbKey drbKey);
    virtual unsigned long getDlArrivedPktsPerDrb(DrbKey drbKey);  // DL PDCP SDUs entering the gNB PDCP
    virtual unsigned long getUlRxPktsPerDrb(DrbKey drbKey);       // UL PDCP SDUs received at the gNB PDCP
    virtual void resetStatsPerDrb(DrbKey drbKey);
    virtual void resetDelayCounterPerUe(MacNodeId id, bool gbr);

    virtual double getUlDelayStatsPerUe(MacNodeId id);
    virtual void resetUlDelayCounterPerUe(MacNodeId id);

    virtual double getThroughputStatsPerUe(MacNodeId id, bool gbr);
    virtual void resetThroughputCounterPerUe(MacNodeId id, bool gbr);
};

} //namespace

#endif

