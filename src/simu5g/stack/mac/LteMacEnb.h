//
//                  Simu5G
//
// Copyright (C) 2012-2021 Giovanni Nardini, Giovanni Stea, Antonio Virdis et al. (University of Pisa)
// Copyright (C) 2022-2026 Giovanni Nardini, Giovanni Stea et al. (University of Pisa)
//
// This file is part of a software released under the license included in file
// "license.pdf". Please read LICENSE and README files before using it.
// The above files and the present reference are part of the software itself,
// and cannot be removed from it.
//

#ifndef _LTE_LTEMACENB_H_
#define _LTE_LTEMACENB_H_

#include <inet/common/ModuleRefByPar.h>

#include "simu5g/common/cellInfo/CellInfo.h"
#include "simu5g/stack/mac/LteMacBase.h"
#include "simu5g/stack/mac/amc/LteAmc.h"
#include "simu5g/common/LteCommon.h"
#include "simu5g/background/trafficGenerator/IBackgroundTrafficManager.h"
#include "simu5g/stack/mac/DrbQosEntry.h"
#include "simu5g/stack/mac/RrmPolicy.h"

namespace simu5g {

using namespace omnetpp;

class MacBsr;
class LteAmc;
class LteSchedulerEnbDl;
class LteSchedulerEnbUl;
class ConflictGraph;
class LteHarqProcessRx;

class LteMacEnb : public LteMacBase
{
  protected:
    /// Local CellInfo
    inet::ModuleRefByPar<CellInfo> cellInfo_;

    /// Lte AMC module
    LteAmc *amc_ = nullptr;

    /// List of scheduled users (one per carrier) - Downlink
    std::map<GHz, LteMacScheduleList> *scheduleListDl_ = nullptr;

    // For NR-SO DL cids: number of RLC PDUs requested this TTI (>1 = multiplexed into
    // one MAC PDU). The MAC PDU is built only once all of them have arrived from RLC.
    std::map<MacCid, unsigned int> soExpectedSdus_;

    int eNodeBCount;

    /// Reference to the background traffic manager
    std::map<GHz, IBackgroundTrafficManager *> bgTrafficManager_;

    /*******************************************************************************************/

    /// Number of RACH preambles for contention-based random access
    int numPreambles_ = 64;

    /// Pending RAC requests received during this TTI, grouped by preamble index.
    /// Resolved at the start of handleSelfMessage() to detect collisions.
    std::map<int, std::vector<inet::Packet *>> pendingRacRequests_;

    /// Buffer for the BSRs
    /// In the key (MacCid), lcid is a BsrType: one of SHORT_BSR, D2D_SHORT_BSR, D2D_MULTI_SHORT_BSR.
    std::map<MacCid, LteMacBuffer*> bsrbuf_;

    /// Lte Mac Scheduler - Downlink
    LteSchedulerEnbDl *enbSchedulerDl_ = nullptr;

    /// Lte Mac Scheduler - Uplink
    LteSchedulerEnbUl *enbSchedulerUl_ = nullptr;

    /// Maps to keep track of nodes that need a retransmission to be scheduled
    std::map<GHz, int> needRtxDl_;
    std::map<GHz, int> needRtxUl_;
    std::map<GHz, int> needRtxD2D_;

    /**
     * Reads MAC parameters for eNb and performs initialization.
     */
    void initialize(int stage) override;

    /**
     * Analyze gate of incoming packet
     * and call proper handler
     */
    void handleMessage(cMessage *msg) override;

    /**
     * Creates scheduling grants (one for each nodeId) according to the Schedule List.
     * It sends them to the lower layer.
     */
    virtual void sendGrants(std::map<GHz, LteMacScheduleList> *scheduleList);

    /**
     * macPduMake() creates MAC PDUs (one for each CID)
     * by extracting SDUs from Real Mac Buffers according
     * to the Schedule List (stored after scheduling).
     * It sends them to H-ARQ.
     */
    void macPduMake(MacCid cid) override;

    /**
     * macPduUnmake() extracts SDUs from a received MAC
     * PDU and sends them to the upper layer.
     *
     * On ENB it also extracts the BSR Control Element
     * and stores it in the BSR buffer (for the cid from
     * which the packet was received).
     *
     * @param pkt container packet
     */
    void macPduUnmake(cPacket *pkt) override;

    /**
     * macSduRequest() sends a message to the RLC layer
     * requesting MAC SDUs (one for each CID),
     * according to the Schedule List.
     */
    virtual void macSduRequest();

    /**
     * bufferizeBsr() works much like bufferizePacket()
     * but only saves the BSR in the corresponding virtual
     * buffer, eventually creating it if a queue for that
     * cid does not exist yet.
     *
     * @param bsr bsr to store
     * @param cid connection id for this bsr
     */
    void bufferizeBsr(MacBsr *bsr, MacCid cid);

    /**
     * createBsrBuffer() creates a new BSR buffer for the given CID
     *
     * @param cid connection id for this bsr
     * @return pointer to the newly created LteMacBuffer
     */
    LteMacBuffer *createBsrBuffer(MacCid cid);

    /**
     * bufferizePacket() is called every time a packet is
     * received from the upper layer.
     *
     * @param pkt Packet to be buffered
     * @return TRUE if the packet was buffered successfully, FALSE otherwise.
     */
    bool bufferizePacket(cPacket *pkt) override;

    /**
     * handleUpperMessage() is called every time a packet is
     * received from the upper layer.
     */
    void handleUpperMessage(cPacket *pkt) override;

    /**
     * Main loop.
     */
    void handleSelfMessage() override;
    /**
     * macHandleFeedbackPkt is called every time a feedback packet arrives on MAC.
     */
    void macHandleFeedbackPkt(cPacket *pkt) override;

    /*
     * Buffers incoming RAC requests for preamble collision detection.
     */
    void macHandleRac(cPacket *pkt) override;

    /*
     * Resolves buffered RAC requests: detects preamble collisions and sends
     * success/failure responses. Called at the start of each TTI.
     */
    void resolveRacCollisions();

    /*
     * Update UserTxParam stored in every lteMacPdu when an RTX changes this information.
     */
    void updateUserTxParam(cPacket *pkt) override;

    /**
     * Flush Tx H-ARQ buffers for all users.
     */
    virtual void flushHarqBuffers();

  public:

    LteMacEnb();
    ~LteMacEnb() override;

    /// Returns the BSR virtual buffers.
    LteMacBuffer *getBsrVirtualBuffer(MacCid cid)
    {
        auto it = bsrbuf_.find(cid);
        if (it == bsrbuf_.end())
            throw cRuntimeError("LteMacBase::getBsrVirtualBuffer - Buffer for CID %s not found", cid.str().c_str());
        return it->second;
    }

    // Bytes queued for a connection as the scheduler sees them (DL: MAC virtual buffer, UL: last
    // BSR); 0 if the connection has no buffer (yet). Non-throwing, unlike the getters around it.
    unsigned int getBufferOccupancy(MacCid cid, Direction dir);

    // Emulated UL configured grant (RicManagedScheduler, UL min share): if the UE has no pending
    // BSR, pretend it reported `bytes` so the UL scheduler grants it without waiting for the
    // SR/BSR cycle. A later real BSR overwrites the virtual one (bufferizeBsr keeps one entry).
    void injectVirtualBsr(MacCid cid, unsigned int bytes);

    // Returns list of active buffer CIDs
    std::vector<MacCid> getActiveBsrVirtualBufferCids()
    {
        std::vector<MacCid> activeCids;
        activeCids.reserve(bsrbuf_.size());
        for (const auto& [cid,_] : bsrbuf_)
            activeCids.push_back(cid);
        return activeCids;
    }

    /**
     * deleteQueues() on ENB performs actions
     * from the base class and also deletes the BSR buffer.
     *
     * @param nodeId id of node performing handover.
     */
    void deleteQueues(MacNodeId nodeId) override;

    /**
     * Getter for AMC module.
     */
    virtual LteAmc *getAmc()
    {
        return amc_;
    }

    /**
     * Getter for cellInfo.
     */
    virtual CellInfo *getCellInfo();

    /**
     * Getter for the backgroundTrafficManager.
     */
    virtual IBackgroundTrafficManager *getBackgroundTrafficManager(GHz carrierFrequency)
    {
        if (bgTrafficManager_.find(carrierFrequency) == bgTrafficManager_.end())
            throw cRuntimeError("LteMacEnb::getBackgroundTrafficManager - carrier frequency [%f] not valid.", carrierFrequency.get());
        return bgTrafficManager_[carrierFrequency];
    }

    /**
     * Returns the number of system antennas (MACRO included).
     */
    virtual int getNumAntennas();

    /**
     * Returns the scheduling discipline for the given direction.
     * @param dir link direction.
     */
    SchedDiscipline getSchedDiscipline(Direction dir);

    /*
     * Return the current active set (active connections).
     * @param direction
     */
    ActiveSet *getActiveSet(Direction dir);

    /*
     * Inform the base station that the given node will need a retransmission.
     */
    virtual void signalProcessForRtx(MacNodeId nodeId, GHz carrierFrequency, Direction dir, bool rtx = true);

    /*
     * Get the number of nodes requesting retransmissions for the given carrier.
     */
    virtual int getProcessForRtx(GHz carrierFrequency, Direction dir);

    void cqiStatistics(MacNodeId id, Direction dir, LteFeedback fb);

    // Get band occupation for this/previous TTI. Used for interference computation purposes.
    unsigned int getDlBandStatus(Band b);
    unsigned int getDlPrevBandStatus(Band b);
    virtual bool isReuseD2DEnabled()
    {
        return false;
    }

    virtual bool isReuseD2DMultiEnabled()
    {
        return false;
    }

    virtual ConflictGraph *getConflictGraph();

    // Get DRB QoS map (DrbKey -> QoS entry). Override in subclasses.
    virtual const std::map<DrbKey, DrbQosEntry> *getDrbQosMap() { return nullptr; }

    // Get the per-UE RRM policy map (set via RIC CONTROL, see
    // E2AgentApp::onControlRequest). Override in subclasses.
    virtual const std::map<MacNodeId, RrmPolicy> *getRrmPolicyMap() { return nullptr; }

    // Get the per-DRB RRM policy map (DrbKey = UE + DRB). Takes precedence over
    // the per-UE map for that DRB. Override in subclasses.
    virtual const std::map<DrbKey, RrmPolicy> *getRrmDrbPolicyMap() { return nullptr; }

    // Per-DRB scheduling counters written by RicManagedScheduler (nullptr if unsupported).
    virtual std::map<DrbKey, RrmSchedStats> *getRrmSchedStats() { return nullptr; }

    /*
     * @author Alessandro Noferi
     * Gets percentage of block utilized during the last TTI.
     * @param dir UL or DL.
     */
    double getUtilization(Direction dir);

    /* Same as getUtilization(dir), but only for blocks granted to GBR/non-GBR
     * DRBs (see LteSchedulerEnb::getUtilization(bool)).
     */
    double getUtilization(Direction dir, bool gbr);

    /* Gets the number of active users based on the direction.
     * A user is active (according to TS 136 314) if:
     * - it has buffered data in MAC RLC or PDCP layers -> ActiveSet.
     * - it has data for which HARQ transmission has not yet terminated -> !EMPTY HarqBuffer.
     *
     * @param direction
     */
    int getActiveUesNumber(Direction dir);

    /* Same as getActiveUesNumber(dir), but counting only UEs with at least one
     * DRB of the requested GBR/non-GBR class active (see getDrbQosMap()). MAC/RLC
     * buffer checks are per-DRB precise; HARQ buffers and the UL RLC/PDCP active
     * sets carry no per-DRB granularity, so a UE active there is attributed to a
     * bucket iff it has at least one DRB of that type configured at all (a UE
     * with both GBR and non-GBR DRBs active via one of those paths is counted in
     * both buckets -- a known approximation, see doc/fixes).
     */
    int getActiveUesNumber(Direction dir, bool gbr);

};

} //namespace

#endif
