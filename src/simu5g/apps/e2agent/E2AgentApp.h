//
//                  Simu5G
//
// E2AgentApp: the E2 Node side of the O-RAN E2 interface for a Simu5G gNB.
// Links directly against the e2sim library (E2AP/SCTP) and two standalone
// bridges: libe2sim_kpm.so (E2SM-KPM v4.00 encoding, RAN function 2) and
// libe2sim_rc.so (E2SM-RC encoding/decoding, RAN function 3) so the
// simulated gNB can perform the E2 Setup procedure against a real Near-RT
// RIC, accept KPM subscriptions and RIC Control requests, and periodically
// send RIC Indication messages carrying KPIs read from the sibling
// BaseStationStatsCollector/UeStatsCollector.
//
// Two report styles: Style 1 (cell-level PRB usage) and Style 2 (per-UE
// non-GBR delay/PDR, subscribed via ActionDefinition-Format2 -- see
// kpm_bridge.h for the ueID->MacNodeId convention). Style 5 (per-UE
// throughput) is still not wired up: it depends on RLC burst-accounting
// semantics (RlcUmRxEntityBase::handleBurst) that have not been validated
// for non-zero output on this codebase yet.
//
// RIC CONTROL: only E2SM-RC Style 2 / Action 6 (RRM Policy Ratio -- per-UE
// PRB quota) is supported, decoded via rc_bridge.h using the same
// ueID.gNB-DU-UEID.gNB-CU-UE-F1AP-ID convention as KPM Style 2.
//

#ifndef _LTE_E2AGENTAPP_H_
#define _LTE_E2AGENTAPP_H_

#include <omnetpp.h>
#include <fstream>
#include <functional>
#include <set>
#include <inet/common/scheduler/RealTimeScheduler.h>

#include <e2sim.hpp>

#include "simu5g/corenetwork/statsCollector/BaseStationStatsCollector.h"
#include "simu5g/stack/mac/LteMacEnbD2D.h"
#include "simu5g/stack/packetFlowObserver/PacketFlowObserverEnb.h"
#include "simu5g/stack/sdap/NrSdap.h"

namespace simu5g {

using namespace omnetpp;

class E2AgentApp : public cSimpleModule, public inet::RealTimeScheduler::ICallback
{
  private:
    // RAN function used for E2SM-KPM throughout, matching the ran_func_id
    // the oran-sc-ric reference xApps (xApps/python/kpm_mon_xapp.py) target
    // by default.
    static constexpr long ranFunctionId_ = 2;

    // RAN function used for E2SM-RC (RIC CONTROL), matching the ran_func_id
    // e2sm_rc_module.py hardcodes on the RIC/xApp side.
    static constexpr long ranFunctionIdRc_ = 3;

    E2Sim e2sim_;
    inet::RealTimeScheduler *rtScheduler_ = nullptr;
    int fd_ = -1;

    BaseStationStatsCollector *collector_ = nullptr;
    LteMacEnbD2D *mac_ = nullptr;
    // Optional: sdap submodule is conditional on hasSdap (NrNicEnb.ned), so
    // this stays nullptr when SDAP isn't instantiated -- guarded at every
    // read site, never check_and_cast'd blindly like mac_/collector_.
    NrSdap *sdap_ = nullptr;

    std::vector<uint8_t> gnbIdBytes_;   // 4 raw bytes, E2AP GlobalE2node-gNB-ID
    std::vector<uint8_t> plmnIdBytes_;  // 3 raw bytes, 3GPP TS 24.008 BCD PLMN

    // One active RIC subscription's accepted actions. Style 1 actions are
    // cell-level (macNodeId unused); Style 2 actions each target one UE
    // (macNodeId decoded from that action's ActionDefinition-Format2.ueID,
    // see kpm_bridge_decode_action_definition). Only one subscription
    // *request* (one requestorId/instanceId) is tracked at a time -- see
    // Simu5G/doc/fixes for the scope rationale.
    struct Subscription {
        long ricActionId;
        int style;
        MacNodeId macNodeId;
    };
    std::vector<Subscription> subscriptions_;

    long ricRequestorId_ = 0;
    long ricInstanceId_ = 0;
    long seqNum_ = 1;

    cMessage *reportTimer_ = nullptr;

    // Lock-step mode and per-DRB table, see E2AgentApp.ned
    bool lockstep_ = false;
    PacketFlowObserverEnb *observer_ = nullptr;
    std::set<DrbKey> pendingControls_;  // DRBs reported in this period whose RIC CONTROL has not arrived
    std::map<DrbKey, RrmPolicy> receivedPolicies_;  // arrived, applied when controlDelay_ is over
    simtime_t controlDelay_;
    simtime_t reportTime_;
    cMessage *applyTimer_ = nullptr;
    // Real time the simulation stood still waiting for the xApp
    long numDecisions_ = 0, numWaits_ = 0;
    double totalWaitS_ = 0, maxWaitS_ = 0;
    std::ofstream policyLog_;

    void waitForRic(const std::function<bool()>& done, const char *what);
    void sendCellDrbIndication(long ricActionId);
    void applyReceivedPolicies();
    void onDrbPolicy(MacNodeId ue, int drb, int minPermille, int maxPermille, int dedicatedPermille);

    void onSubscriptionRequest(E2AP_PDU_t *pdu);
    void onControlRequest(E2AP_PDU_t *pdu);
    void sendIndications();
    void sendStyle1Indication(long ricActionId);
    void sendStyle2Indication(long ricActionId, MacNodeId macNodeId);

  public:
    ~E2AgentApp() override;

  protected:
    int numInitStages() const override { return inet::INITSTAGE_LAST + 1; }
    void initialize(int stage) override;
    void handleMessage(cMessage *msg) override;
    void finish() override;

    bool notify(int fd) override;
};

} // namespace simu5g

#endif
