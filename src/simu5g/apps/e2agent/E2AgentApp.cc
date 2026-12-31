//
//                  Simu5G
//
// See E2AgentApp.h.
//

#include "simu5g/apps/e2agent/E2AgentApp.h"

#include "simu5g/corenetwork/statsCollector/UeStatsCollector.h"

#include <encode_e2apv1.hpp>
#include <kpm_bridge.h>
#include <rc_bridge.h>

extern "C" {
#include "InitiatingMessage.h"
#include "ProtocolIE-Field.h"
#include "ProtocolIE-SingleContainer.h"
#include "RICsubscriptionRequest.h"
#include "RICsubscriptionDetails.h"
#include "RICactions-ToBeSetup-List.h"
#include "RICaction-ToBeSetup-Item.h"
#include "RICactionType.h"
#include "RICrequestID.h"
#include "RICcontrolRequest.h"
#include "CauseRICrequest.h"
}

#include <cerrno>
#include <chrono>
#include <cmath>
#include <poll.h>
#include <cstdlib>
#include <cstring>

namespace simu5g {

Define_Module(E2AgentApp);

namespace {

// "8 hex chars" -> 4 raw bytes, per E2AgentApp.ned's gnbId contract (matches
// e2sim's setup-request encoder, which expects a 4-byte GlobalE2node-gNB-ID).
std::vector<uint8_t> hexStringToBytes(const std::string &hex)
{
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2);
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back((uint8_t)std::stoul(hex.substr(i, 2), nullptr, 16));
    }
    return out;
}

// 3GPP TS 24.008 10.5.1.13 BCD-encodes a "MCC[3]+MNC[2 or 3]" digit string
// (e.g. "00101") into the 3 raw bytes expected wherever e2sim/E2SM-KPM take
// a plmn_id buffer.
std::vector<uint8_t> encodePlmnBcd(const std::string &mccMnc)
{
    if (mccMnc.size() != 5 && mccMnc.size() != 6)
        throw cRuntimeError("E2AgentApp: plmnId must be 5 or 6 digits (MCC+MNC), got '%s'", mccMnc.c_str());

    auto digit = [&](size_t i) -> uint8_t { return (uint8_t)(mccMnc[i] - '0'); };

    uint8_t mcc1 = digit(0), mcc2 = digit(1), mcc3 = digit(2);
    uint8_t mnc1 = digit(3), mnc2 = digit(4);
    uint8_t mnc3 = (mccMnc.size() == 6) ? digit(5) : 0xF;

    std::vector<uint8_t> out(3);
    out[0] = (uint8_t)((mcc2 << 4) | mcc1);
    out[1] = (uint8_t)((mnc3 << 4) | mcc3);
    out[2] = (uint8_t)((mnc2 << 4) | mnc1);
    return out;
}

} // namespace

E2AgentApp::~E2AgentApp()
{
    cancelAndDelete(reportTimer_);
    cancelAndDelete(applyTimer_);
}

void E2AgentApp::initialize(int stage)
{
    cSimpleModule::initialize(stage);
    if (stage != inet::INITSTAGE_LAST)
        return;

    collector_ = check_and_cast<BaseStationStatsCollector *>(getModuleByPath(par("statsCollectorModule").stringValue()));
    mac_ = check_and_cast<LteMacEnbD2D *>(getModuleByPath(par("macModule").stringValue()));

    // sdap is conditional (hasSdap in NrNicEnb.ned) -- unlike mac_/collector_
    // above, getModuleByPath() legitimately returns nullptr here, so guard
    // instead of check_and_cast'ing blindly.
    if (cModule *sdapMod = getModuleByPath(par("sdapModule").stringValue()))
        sdap_ = check_and_cast<NrSdap *>(sdapMod);

    gnbIdBytes_ = hexStringToBytes(par("gnbId").stdstringValue());
    if (gnbIdBytes_.size() != 4)
        throw cRuntimeError("E2AgentApp: gnbId must decode to exactly 4 bytes (8 hex chars), got %zu bytes",
                             gnbIdBytes_.size());

    plmnIdBytes_ = encodePlmnBcd(par("plmnId").stdstringValue());

    // Build & register the E2SM-KPM RAN Function Description advertised at E2 Setup.
    uint8_t *rfdBuf = nullptr;
    long rfdLen = kpm_bridge_ran_function_description(&rfdBuf);
    if (rfdLen < 0)
        throw cRuntimeError("E2AgentApp: failed to encode the E2SM-KPM RAN Function Description");

    auto *rfdOstr = (OCTET_STRING_t *)calloc(1, sizeof(OCTET_STRING_t));
    rfdOstr->buf = rfdBuf;
    rfdOstr->size = (size_t)rfdLen;
    e2sim_.register_e2sm(ranFunctionId_, rfdOstr);

    e2sim_.register_subscription_callback(ranFunctionId_,
            [this](E2AP_PDU_t *pdu) { onSubscriptionRequest(pdu); });

    // Build & register the E2SM-RC RAN Function Description (Style 2 / Action 6
    // only -- see rc_bridge.h). RIC CONTROL dispatches via register_sm_callback
    // (e2ap_message_handler.cpp's e2ap_handle_RICControlRequest), a pre-existing
    // e2sim mechanism that had no caller anywhere in this project until now.
    uint8_t *rcRfdBuf = nullptr;
    long rcRfdLen = rc_bridge_ran_function_description(&rcRfdBuf);
    if (rcRfdLen < 0)
        throw cRuntimeError("E2AgentApp: failed to encode the E2SM-RC RAN Function Description");

    auto *rcRfdOstr = (OCTET_STRING_t *)calloc(1, sizeof(OCTET_STRING_t));
    rcRfdOstr->buf = rcRfdBuf;
    rcRfdOstr->size = (size_t)rcRfdLen;
    e2sim_.register_e2sm(ranFunctionIdRc_, rcRfdOstr);

    e2sim_.register_sm_callback(ranFunctionIdRc_,
            [this](E2AP_PDU_t *pdu) { onControlRequest(pdu); });

    lockstep_ = par("lockstep");
    if (!lockstep_)
        rtScheduler_ = check_and_cast<inet::RealTimeScheduler *>(getSimulation()->getScheduler());

    controlDelay_ = par("controlDelay");
    if (controlDelay_ < 0 || controlDelay_ >= par("reportingPeriod").doubleValue())
        throw cRuntimeError("E2AgentApp: controlDelay must be in [0, reportingPeriod)");
    if (controlDelay_ > 0 && !lockstep_)
        throw cRuntimeError("E2AgentApp: controlDelay needs lockstep = true");
    applyTimer_ = new cMessage("e2ApplyTimer");

    std::string policyLogFile = par("policyLogFile").stdstringValue();
    if (!policyLogFile.empty()) {
        policyLog_.open(policyLogFile);
        if (!policyLog_)
            throw cRuntimeError("E2AgentApp: cannot open policyLogFile '%s'", policyLogFile.c_str());
        policyLog_ << "t,ue,drb,dl_max_permille,dl_min_permille,dl_dedicated_permille,t_applied,wait_ms\n";
    }

    reportTimer_ = new cMessage("e2ReportTimer");

    std::string gnbIdRaw(reinterpret_cast<const char *>(gnbIdBytes_.data()), gnbIdBytes_.size());
    std::string plmnIdRaw(reinterpret_cast<const char *>(plmnIdBytes_.data()), plmnIdBytes_.size());

    fd_ = e2sim_.connect_and_setup(par("ricAddress").stdstringValue(), par("ricPort"), par("localPort"),
                                    gnbIdRaw, plmnIdRaw);
    if (fd_ < 0) {
        throw cRuntimeError("E2AgentApp: failed to connect to the Near-RT RIC at %s:%d",
                             par("ricAddress").stringValue(), (int)par("ricPort"));
    }

    EV_INFO << "E2AgentApp: E2 Setup Request sent to " << par("ricAddress").stringValue()
            << ":" << (int)par("ricPort") << " (fd=" << fd_ << ")" << endl;

    if (lockstep_) {
        // Report before RicPolicySweepApp's event of the same instant, which clears the counters
        reportTimer_->setSchedulingPriority(-1);
        waitForRic([this]() { return !subscriptions_.empty(); }, "a RIC subscription");
    }
    else
        rtScheduler_->addCallback(fd_, this);
}

void E2AgentApp::waitForRic(const std::function<bool()>& done, const char *what)
{
    using clock = std::chrono::steady_clock;
    auto deadline = clock::now() + std::chrono::duration_cast<clock::duration>(
            std::chrono::duration<double>(par("lockstepTimeout").doubleValue()));
    while (!done()) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - clock::now()).count();
        if (left <= 0)
            throw cRuntimeError("E2AgentApp: lock-step timeout waiting for %s (%zu DRB(s) without RIC CONTROL)",
                    what, pendingControls_.size());
        pollfd p{fd_, POLLIN, 0};
        int r = poll(&p, 1, (int)std::min<long long>(left, 1000));
        if (r < 0 && errno != EINTR)
            throw cRuntimeError("E2AgentApp: poll() on the RIC socket failed: %s", strerror(errno));
        if (r > 0 && !e2sim_.receive_and_dispatch())
            throw cRuntimeError("E2AgentApp: the RIC closed the connection while waiting for %s", what);
    }
}

bool E2AgentApp::notify(int fd)
{
    Enter_Method("notify");
    ASSERT(fd == fd_);

    if (!e2sim_.receive_and_dispatch()) {
        EV_WARN << "E2AgentApp: RIC connection closed (fd=" << fd_ << ")" << endl;
        rtScheduler_->removeCallback(fd_, this);
        close(fd_);
        fd_ = -1;
        cancelEvent(reportTimer_);
        subscriptions_.clear();
    }
    return true;
}

void E2AgentApp::onSubscriptionRequest(E2AP_PDU_t *sub_req_pdu)
{
    Enter_Method("onSubscriptionRequest");

    RICsubscriptionRequest_t orig_req =
            sub_req_pdu->choice.initiatingMessage->value.choice.RICsubscriptionRequest;

    int count = orig_req.protocolIEs.list.count;
    auto **ies = (RICsubscriptionRequest_IEs_t **)orig_req.protocolIEs.list.array;

    std::vector<long> actionIdsAccept;
    std::vector<long> actionIdsReject;

    for (int i = 0; i < count; i++) {
        RICsubscriptionRequest_IEs_t *next_ie = ies[i];

        switch (next_ie->value.present) {
            case RICsubscriptionRequest_IEs__value_PR_RICrequestID: {
                RICrequestID_t reqId = next_ie->value.choice.RICrequestID;
                ricRequestorId_ = reqId.ricRequestorID;
                ricInstanceId_ = reqId.ricInstanceID;
                break;
            }
            case RICsubscriptionRequest_IEs__value_PR_RICsubscriptionDetails: {
                RICsubscriptionDetails_t subDetails = next_ie->value.choice.RICsubscriptionDetails;
                RICactions_ToBeSetup_List_t actionList = subDetails.ricAction_ToBeSetup_List;

                int actionCount = actionList.list.count;
                auto **item_array = actionList.list.array;

                for (int a = 0; a < actionCount; a++) {
                    auto *item = (RICaction_ToBeSetup_ItemIEs *)item_array[a];
                    RICactionID_t actionId = item->value.choice.RICaction_ToBeSetup_Item.ricActionID;
                    RICactionType_t actionType = item->value.choice.RICaction_ToBeSetup_Item.ricActionType;
                    RICactionDefinition_t *actionDef = item->value.choice.RICaction_ToBeSetup_Item.ricActionDefinition;

                    long macNodeId = 0;
                    int style = (actionType == RICactionType_report && actionDef != nullptr)
                            ? kpm_bridge_decode_action_definition(actionDef->buf, (long)actionDef->size, &macNodeId)
                            : 0;

                    if (style == 0) {
                        actionIdsReject.push_back(actionId);
                        continue;
                    }

                    if (style == KPM_BRIDGE_STYLE_CELL_DRB) {
                        cModule *sweep = getModuleByPath(par("policySweepModule").stringValue());
                        if (sweep == nullptr || sweep->par("reportingPeriod").doubleValue() != par("reportingPeriod").doubleValue()
                                || strcmp(sweep->par("mode").stringValue(), "none") != 0)
                            throw cRuntimeError("E2AgentApp: the cell DRB table needs policySweep (hasPolicySweep = true) "
                                    "in mode \"none\" with the same reportingPeriod");
                        observer_ = check_and_cast<PacketFlowObserverEnb *>(getModuleByPath(par("packetFlowObserverModule").stringValue()));
                    }

                    subscriptions_.push_back({(long)actionId, style, MacNodeId(macNodeId)});
                    actionIdsAccept.push_back(actionId);
                }
                break;
            }
            default:
                break;
        }
    }

    auto *resp_pdu = (E2AP_PDU *)calloc(1, sizeof(E2AP_PDU));
    e2sim_.generate_e2apv1_subscription_response_success(
            resp_pdu,
            actionIdsAccept.empty() ? nullptr : actionIdsAccept.data(),
            actionIdsReject.empty() ? nullptr : actionIdsReject.data(),
            (int)actionIdsAccept.size(), (int)actionIdsReject.size(),
            ricRequestorId_, ricInstanceId_);
    e2sim_.encode_and_send_sctp_data(resp_pdu);

    if (!actionIdsAccept.empty()) {
        // reportTimer_ is shared across all subscriptions (sendIndications() iterates
        // subscriptions_ each time it fires) -- a second concurrent subscription request
        // must not reschedule a timer that an earlier one already armed, or scheduleAt()
        // aborts the run ("message is currently scheduled"). Only the first accepted
        // subscription needs to start the timer; handleMessage() keeps it running as
        // long as subscriptions_ is non-empty.
        if (!reportTimer_->isScheduled()) {
            double period = par("reportingPeriod").doubleValue();
            scheduleAt(simTime() + period, reportTimer_);
        }
        EV_INFO << "E2AgentApp: RIC Subscription accepted (requestorId=" << ricRequestorId_
                << ", instanceId=" << ricInstanceId_ << ", " << actionIdsAccept.size() << " action(s))" << endl;
    }
}

// Dispatched via register_sm_callback(ranFunctionIdRc_, ...) from
// e2ap_message_handler.cpp's e2ap_handle_RICControlRequest. Unlike
// SubscriptionCallback's subscribe-once-report-many-times shape, a control
// request is one-shot: decode, apply (Phase 3, not yet wired here), and
// respond Ack/Failure immediately -- there is no other way for this
// self-contained callback to report success/failure, since SmCallback
// itself returns void.
void E2AgentApp::onControlRequest(E2AP_PDU_t *pdu)
{
    RICcontrolRequest_t req = pdu->choice.initiatingMessage->value.choice.RICcontrolRequest;
    int count = req.protocolIEs.list.count;
    auto **ies = (RICcontrolRequest_IEs_t **)req.protocolIEs.list.array;

    long reqRequestorId = 0, reqInstanceId = 0;
    OCTET_STRING_t *headerOstr = nullptr, *messageOstr = nullptr;

    for (int i = 0; i < count; i++) {
        RICcontrolRequest_IEs_t *next_ie = ies[i];
        switch (next_ie->value.present) {
            case RICcontrolRequest_IEs__value_PR_RICrequestID:
                reqRequestorId = next_ie->value.choice.RICrequestID.ricRequestorID;
                reqInstanceId = next_ie->value.choice.RICrequestID.ricInstanceID;
                break;
            case RICcontrolRequest_IEs__value_PR_RICcontrolHeader:
                headerOstr = &next_ie->value.choice.RICcontrolHeader;
                break;
            case RICcontrolRequest_IEs__value_PR_RICcontrolMessage:
                messageOstr = &next_ie->value.choice.RICcontrolMessage;
                break;
            default:
                break;
        }
    }

    long macNodeId = 0;
    int minRatio = 0, maxRatio = 0, dedicatedRatio = 0, drb = -1;
    bool haveBuffers = headerOstr != nullptr && messageOstr != nullptr;
    // Vendor form first: one DRB, DL, per mille (the two decoders are mutually exclusive)
    bool perDrb = haveBuffers &&
            rc_bridge_decode_control_request_drb(headerOstr->buf, (long)headerOstr->size,
                                                 messageOstr->buf, (long)messageOstr->size,
                                                 &macNodeId, &drb, &minRatio, &maxRatio, &dedicatedRatio);
    bool decoded = !perDrb && headerOstr != nullptr && messageOstr != nullptr &&
            rc_bridge_decode_control_request(headerOstr->buf, (long)headerOstr->size,
                                              messageOstr->buf, (long)messageOstr->size,
                                              &macNodeId, &minRatio, &maxRatio, &dedicatedRatio);

    auto *resp_pdu = (E2AP_PDU *)calloc(1, sizeof(E2AP_PDU));
    if (perDrb) {
        onDrbPolicy(MacNodeId(macNodeId), drb, minRatio, maxRatio, dedicatedRatio);
        encoding::generate_e2apv1_control_acknowledge(resp_pdu, reqRequestorId, reqInstanceId, ranFunctionIdRc_);
    }
    else if (decoded) {
        // Actuation: min/max/dedicated PRB ratios, same in DL and UL, converted
        // from E2SM-RC percent to RrmPolicy's per mille (see RrmPolicy.h). Has no
        // effect at all unless the gNB's scheduler discipline is
        // "RIC_MANAGED" (RicManagedScheduler reads this map; the default
        // "QOS_PF" scheduler, QoSAwareScheduler, never looks at it).
        mac_->setRrmPolicy(MacNodeId(macNodeId), RrmPolicy::fromPercent(minRatio, maxRatio, dedicatedRatio));
        EV_INFO << "E2AgentApp: RIC Control accepted (macNodeId=" << macNodeId
                << ", minPrbRatio=" << minRatio << ", maxPrbRatio=" << maxRatio
                << ", dedicatedPrbRatio=" << dedicatedRatio << ")" << endl;
        encoding::generate_e2apv1_control_acknowledge(resp_pdu, reqRequestorId, reqInstanceId, ranFunctionIdRc_);
    }
    else {
        EV_WARN << "E2AgentApp: RIC Control request did not decode as Style 2/Action 6, rejecting" << endl;
        encoding::generate_e2apv1_control_failure(resp_pdu, reqRequestorId, reqInstanceId, ranFunctionIdRc_,
                                                   CauseRICrequest_control_message_invalid);
    }
    e2sim_.encode_and_send_sctp_data(resp_pdu);
}

void E2AgentApp::onDrbPolicy(MacNodeId ue, int drb, int minPermille, int maxPermille, int dedicatedPermille)
{
    RrmPolicy policy;  // UL: no policy
    policy.dl = {minPermille, maxPermille, dedicatedPermille};
    policy.dl.normalize();
    DrbKey key(ue, DrbId(drb));
    receivedPolicies_[key] = policy;
    pendingControls_.erase(key);
    EV_INFO << "E2AgentApp: RIC Control accepted (macNodeId=" << ue << ", drb=" << drb << ", " << policy.dl << ")" << endl;
    if (!lockstep_) {
        reportTime_ = simTime();
        applyReceivedPolicies();
    }
}

void E2AgentApp::applyReceivedPolicies()
{
    double waitS = 0;
    if (lockstep_) {
        auto start = std::chrono::steady_clock::now();
        waitForRic([this]() { return pendingControls_.empty(); }, "the RIC CONTROL of every DRB");
        waitS = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        numDecisions_++;
        totalWaitS_ += waitS;
        maxWaitS_ = std::max(maxWaitS_, waitS);
        // Below this it is only the time to read and acknowledge messages that were already here
        if (waitS > 0.05)
            numWaits_++;
    }
    for (const auto& [key, policy] : receivedPolicies_) {
        mac_->setRrmPolicy(key.getNodeId(), key.getDrbId(), policy);
        if (policyLog_.is_open())
            policyLog_ << reportTime_.dbl() << ',' << num(key.getNodeId()) << ',' << num(key.getDrbId()) << ','
                       << policy.dl.maxPermille << ',' << policy.dl.minPermille << ',' << policy.dl.dedicatedPermille << ','
                       << simTime().dbl() << ',' << waitS * 1000 << '\n';
    }
    receivedPolicies_.clear();
}

void E2AgentApp::handleMessage(cMessage *msg)
{
    if (msg == reportTimer_) {
        sendIndications();
        if (lockstep_ && !pendingControls_.empty()) {
            reportTime_ = simTime();
            if (controlDelay_ > 0)
                scheduleAt(simTime() + controlDelay_, applyTimer_);
            else
                applyReceivedPolicies();
        }
        if (!subscriptions_.empty())
            scheduleAt(simTime() + par("reportingPeriod").doubleValue(), reportTimer_);
        return;
    }
    if (msg == applyTimer_) {
        applyReceivedPolicies();
        return;
    }
    delete msg;
}

void E2AgentApp::sendIndications()
{
    for (const auto &sub : subscriptions_) {
        if (sub.style == 1)
            sendStyle1Indication(sub.ricActionId);
        else if (sub.style == 2)
            sendStyle2Indication(sub.ricActionId, sub.macNodeId);
        else if (sub.style == KPM_BRIDGE_STYLE_CELL_DRB)
            sendCellDrbIndication(sub.ricActionId);
    }
}

// Same definitions as RicPolicySweepApp::measuredFeatures() / its CSV, which the models were trained on
void E2AgentApp::sendCellDrbIndication(long ricActionId)
{
    const std::map<DrbKey, DrbQosEntry> *qosMap = mac_->getDrbQosMap();
    const std::map<DrbKey, RrmSchedStats> *schedStats = mac_->getRrmSchedStats();
    if (qosMap == nullptr)
        return;

    double cellPrbs = 0;
    if (schedStats != nullptr)
        for (const auto& [key, st] : *schedStats)
            cellPrbs += st.dir[0].sumGrantedBlocks;

    std::vector<long long> values;
    std::set<DrbKey> reported;
    for (const auto& [key, qos] : *qosMap) {
        if (collector_->getUeCollector(key.getNodeId()) == nullptr)
            continue; // UE not (yet) attached to this cell
        RrmSchedStats stats;
        if (schedStats != nullptr) {
            auto it = schedStats->find(key);
            if (it != schedStats->end())
                stats = it->second;
        }
        const auto& s = stats.dir[0];
        MacCid cid(key.getNodeId(), mac_->drbIdToLcid(key.getDrbId()));
        long long row[KPM_DRB_COLS];
        row[KPM_DRB_TIME_MS] = std::llround(simTime().dbl() * 1000);
        row[KPM_DRB_UE] = num(key.getNodeId());
        row[KPM_DRB_DRB] = num(key.getDrbId());
        row[KPM_DRB_GBR] = qos.gbr ? 1 : 0;
        row[KPM_DRB_PDB_MS] = std::llround(qos.delayBudgetMs);
        row[KPM_DRB_PRIORITY] = qos.priorityLevel;
        row[KPM_DRB_DL_DELAY_US] = observer_->getDelayPktCountPerDrb(key) > 0
                ? std::llround(observer_->getDelayStatsPerDrb(key) * 1000) : KPM_BRIDGE_NO_VALUE;
        row[KPM_DRB_DL_BUFFER_BYTES] = mac_->getBufferOccupancy(cid, DL);
        row[KPM_DRB_DL_VOL_BYTES] = observer_->getDataVolumePerDrb(key, DL) / 8;
        row[KPM_DRB_DL_PRBS] = std::llround(s.sumGrantedBlocks);
        row[KPM_DRB_DL_BYTES_PER_PRB_MILLI] = s.activeTtis > 0
                ? std::llround(s.sumBytesPerPrb / s.activeTtis * 1000) : KPM_BRIDGE_NO_VALUE;
        row[KPM_DRB_CELL_DL_PRBS] = std::llround(cellPrbs);
        values.insert(values.end(), row, row + KPM_DRB_COLS);
        reported.insert(key);
    }
    if (reported.empty())
        return;

    uint8_t *hdrBuf = nullptr, *msgBuf = nullptr;
    long hdrLen = kpm_bridge_indication_header("SIMU5G-GNB", &hdrBuf);
    long msgLen = kpm_bridge_cell_drb_message(values.data(), (int)reported.size(),
            std::lround(par("reportingPeriod").doubleValue() * 1000), &msgBuf);
    if (hdrLen < 0 || msgLen < 0)
        throw cRuntimeError("E2AgentApp: failed to encode the cell DRB table (%zu DRBs)", reported.size());

    auto *pdu = (E2AP_PDU *)calloc(1, sizeof(E2AP_PDU));
    e2sim_.generate_e2apv1_indication_request_parameterized(pdu, ricRequestorId_, ricInstanceId_, ranFunctionId_,
                                                              ricActionId, seqNum_++, hdrBuf, (int)hdrLen, msgBuf,
                                                              (int)msgLen);
    e2sim_.encode_and_send_sctp_data(pdu);
    if (lockstep_)
        pendingControls_ = reported;

    free(hdrBuf);
    free(msgBuf);
}

void E2AgentApp::sendStyle1Indication(long ricActionId)
{
    // get_*_total_prb_usage_cell() return a double precisely because the
    // true mean PRB usage is often fractional (e.g. 1.79% with 50 RBs);
    // round here, once, at the boundary where the E2SM-KPM wire format
    // (an ASN.1 INTEGER percentage) actually forces an integer -- rounding
    // any earlier would just reintroduce the "silently reports 0" issue
    // this is fixing (see BaseStationStatsCollector::get_dl_total_prb_usage_cell).
    long dlPrb = std::lround(collector_->get_dl_total_prb_usage_cell());
    long ulPrb = std::lround(collector_->get_ul_total_prb_usage_cell());

    uint8_t *hdrBuf = nullptr;
    long hdrLen = kpm_bridge_indication_header("SIMU5G-GNB", &hdrBuf);

    uint8_t *msgBuf = nullptr;
    long msgLen = kpm_bridge_style1_message(dlPrb, ulPrb, &msgBuf);

    if (hdrLen < 0 || msgLen < 0) {
        EV_WARN << "E2AgentApp: failed to encode Style 1 KPM indication" << endl;
        free(hdrBuf);
        free(msgBuf);
        return;
    }

    auto *pdu = (E2AP_PDU *)calloc(1, sizeof(E2AP_PDU));
    e2sim_.generate_e2apv1_indication_request_parameterized(pdu, ricRequestorId_, ricInstanceId_, ranFunctionId_,
                                                              ricActionId, seqNum_++, hdrBuf, (int)hdrLen, msgBuf,
                                                              (int)msgLen);
    e2sim_.encode_and_send_sctp_data(pdu);

    free(hdrBuf);
    free(msgBuf);
}

void E2AgentApp::sendStyle2Indication(long ricActionId, MacNodeId macNodeId)
{
    if (!collector_->hasUeCollector(macNodeId)) {
        EV_WARN << "E2AgentApp: Style 2 subscription for unknown MacNodeId=" << macNodeId << ", skipping" << endl;
        return;
    }
    UeStatsCollector *ueCollector = collector_->getUeCollector(macNodeId);

    long dlDelay = ueCollector->get_dl_nongbr_delay_ue();
    long ulDelay = ueCollector->get_ul_nongbr_delay_ue();
    long dlPdr = ueCollector->get_dl_nongbr_pdr_ue();
    long ulPdr = ueCollector->get_ul_nongbr_pdr_ue();
    // -1 when sdap_ is absent (hasSdap=false) or the UE has no default DRB/QFI
    // configured -- same "no data" convention as the GBR stubs elsewhere in
    // UeStatsCollector, so a receiving xApp already has to handle it.
    long qfi = sdap_ ? sdap_->getDrbTable().getDefaultDrbQfi(macNodeId) : -1;

    uint8_t *hdrBuf = nullptr;
    long hdrLen = kpm_bridge_indication_header("SIMU5G-GNB", &hdrBuf);

    uint8_t *msgBuf = nullptr;
    long msgLen = kpm_bridge_style2_message(dlDelay, ulDelay, dlPdr, ulPdr, qfi, &msgBuf);

    if (hdrLen < 0 || msgLen < 0) {
        EV_WARN << "E2AgentApp: failed to encode Style 2 KPM indication" << endl;
        free(hdrBuf);
        free(msgBuf);
        return;
    }

    auto *pdu = (E2AP_PDU *)calloc(1, sizeof(E2AP_PDU));
    e2sim_.generate_e2apv1_indication_request_parameterized(pdu, ricRequestorId_, ricInstanceId_, ranFunctionId_,
                                                              ricActionId, seqNum_++, hdrBuf, (int)hdrLen, msgBuf,
                                                              (int)msgLen);
    e2sim_.encode_and_send_sctp_data(pdu);

    free(hdrBuf);
    free(msgBuf);
}

void E2AgentApp::finish()
{
    if (lockstep_) {
        recordScalar("ricDecisions", numDecisions_);
        recordScalar("ricWaits", numWaits_);
        recordScalar("ricTotalWaitRealSeconds", totalWaitS_);
        recordScalar("ricMaxWaitRealSeconds", maxWaitS_);
    }
    if (fd_ >= 0) {
        if (rtScheduler_ != nullptr)
            rtScheduler_->removeCallback(fd_, this);
        close(fd_);
        fd_ = -1;
    }
}

} // namespace simu5g
