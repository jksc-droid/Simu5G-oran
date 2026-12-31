//
//                  Simu5G
//
// Authors: Andras Varga (OpenSim Ltd)
//
// This file is part of a software released under the license included in file
// "license.pdf". Please read LICENSE and README files before using it.
// The above files and the present reference are part of the software itself,
// and cannot be removed from it.
//

#ifndef _RLC_MUX_H_
#define _RLC_MUX_H_

#include <map>
#include <set>
#include <inet/common/ModuleRefByPar.h>

#include "simu5g/common/LteCommon.h"
#include "simu5g/common/LteControlInfo.h"
#include "simu5g/mec/utils/MecCommon.h"

namespace simu5g {

using namespace omnetpp;

class BearerManagement;
class LteMacEnb;

/**
 * @brief Lower-layer RLC packet dispatcher.
 *
 * Owns the RX routing table, which maps each DRB to the index of the
 * toRxEntity gate that serves it. BearerManagement wires the gate and
 * registers the index here.
 */
class RlcMux : public cSimpleModule
{
  protected:
    static simsignal_t receivedPacketFromLowerLayerSignal_;
    static simsignal_t sentPacketToLowerLayerSignal_;

    BearerManagement *bearerManagement_ = nullptr;

    bool hasD2DSupport_ = false;

    cGate *macInGate_ = nullptr;
    cGate *macOutGate_ = nullptr;

    std::map<DrbKey, int> rxGateIndices_;  // DRB -> index of the toRxEntity gate serving it

    // Non-null only at the eNB side (this module also exists, unused for UL
    // throughput, on the UE's own NIC -- RlcMux is a single shared class, no
    // Enb/Ue split like PacketFlowObserverEnb/Ue). Resolved via dynamic_cast on
    // the generic "macModule" sibling, since only LteMacEnb carries drbQosConfig.
    LteMacEnb *macEnb_ = nullptr;

    // true iff drbKey's DRB is configured as GBR (DrbQosEntry::gbr); always false
    // at the UE side (macEnb_ == nullptr) or when there is no drbQosConfig at all.
    bool isGbr(DrbKey drbKey) const;

    typedef std::map<std::pair<MacNodeId, bool>, Throughput> ULThroughputPerUE;
    ULThroughputPerUE ulThroughput_;

    // Same as ulThroughput_, per DRB (UE + DRB id) instead of per (UE, GBR bucket).
    std::map<DrbKey, Throughput> ulThroughputPerDrb_;

  public:
    void registerRxEntity(DrbKey id, int gateIndex);
    void unregisterRxEntity(DrbKey id);
    void activeUeUL(std::set<MacNodeId> *ueSet);

    void addUeThroughput(DrbKey drbKey, Throughput throughput);
    double getUeThroughput(MacNodeId nodeId, bool gbr);
    void resetThroughputStats(MacNodeId nodeId, bool gbr);
    double getDrbThroughput(DrbKey drbKey);  // B/s, 0 with no samples
    void resetDrbThroughput(DrbKey drbKey);

  protected:
    void initialize(int stage) override;
    int numInitStages() const override { return inet::NUM_INIT_STAGES; }
    void handleMessage(cMessage *msg) override;

    virtual void fromMacLayer(cPacket *pkt);
};

} // namespace simu5g

#endif
