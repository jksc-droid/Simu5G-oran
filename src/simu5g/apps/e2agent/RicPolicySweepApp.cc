//
//                  Simu5G
//
// See RicPolicySweepApp.h / .ned.
//

#include "simu5g/apps/e2agent/RicPolicySweepApp.h"
#include "simu5g/corenetwork/statsCollector/UeStatsCollector.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <sstream>

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

namespace simu5g {

Define_Module(RicPolicySweepApp);

RicPolicySweepApp::~RicPolicySweepApp()
{
    cancelAndDelete(timer_);
    cancelAndDelete(applyTimer_);
    unsubscribeAll();
    if (sock_ >= 0)
        ::close(sock_);
}

void RicPolicySweepApp::unsubscribeAll()
{
    if (!subscribed_)
        return;
    cModule *top = getSimulation()->getSystemModule();
    top->unsubscribe(sinrDlSignal_, this);
    top->unsubscribe(sinrUlSignal_, this);
    subscribed_ = false;
}

MacNodeId RicPolicySweepApp::ueIdOf(const cComponent *src)
{
    auto it = sinrSourceUe_.find(src);
    if (it != sinrSourceUe_.end())
        return it->second;
    MacNodeId id = NODEID_NONE;
    for (const cModule *m = src->getParentModule(); m != nullptr; m = m->getParentModule())
        if (m->hasPar("nrMacNodeId")) {
            id = MacNodeId(m->par("nrMacNodeId").intValue());
            break;
        }
    sinrSourceUe_[src] = id;
    return id;
}

void RicPolicySweepApp::receiveSignal(cComponent *source, simsignal_t signalID, double value, cObject *details)
{
    int d = (signalID == sinrUlSignal_) ? 1 : 0;
    MacNodeId ue = ueIdOf(source);
    if (ue == NODEID_NONE)
        return;
    auto& acc = sinr_[ue];
    acc.sum[d] += value;
    acc.n[d]++;
}

void RicPolicySweepApp::initialize(int stage)
{
    if (stage != inet::INITSTAGE_LAST)
        return;

    collector_ = check_and_cast<BaseStationStatsCollector *>(getModuleByPath(par("statsCollectorModule").stringValue()));
    mac_ = check_and_cast<LteMacEnbD2D *>(getModuleByPath(par("macModule").stringValue()));
    rlc_ = check_and_cast<RlcMux *>(getModuleByPath(par("rlcMuxModule").stringValue()));
    observer_ = check_and_cast<PacketFlowObserverEnb *>(getModuleByPath(par("packetFlowObserverModule").stringValue()));
    binder_ = inet::getModuleFromPar<Binder>(par("binderModule"), this);

    std::string mode = par("mode").stdstringValue();
    if (mode == "sweep")
        mode_ = Mode::SWEEP;
    else if (mode == "none")
        mode_ = Mode::NONE;
    else if (mode == "heuristic")
        mode_ = Mode::HEURISTIC;
    else if (mode == "policy")
        mode_ = Mode::POLICY;
    else if (mode == "file")
        mode_ = Mode::FILE;
    else
        throw cRuntimeError("RicPolicySweepApp: unknown mode '%s' (sweep, none, heuristic, policy, file)", mode.c_str());
    if (mode_ == Mode::POLICY)
        connectPolicyServer();

    period_ = par("reportingPeriod");
    startTime_ = par("startTime");
    if (mode_ == Mode::FILE)
        loadPolicyFile();
    minHold_ = par("minHoldPeriods");
    maxHold_ = par("maxHoldPeriods");
    if (minHold_ < 1 || maxHold_ < minHold_)
        throw cRuntimeError("RicPolicySweepApp: need 1 <= minHoldPeriods <= maxHoldPeriods");

    const char *levelPars[3] = {"maxLevels", "minLevels", "dedicatedLevels"};
    for (int p = 0; p < 3; p++) {
        std::stringstream ss(par(levelPars[p]).stdstringValue());
        for (std::string tok; std::getline(ss, tok, ',');) {
            int level = std::stoi(tok);
            if (level < 0 || level > 1000)
                throw cRuntimeError("RicPolicySweepApp: %s level %d out of [0,1000]", levelPars[p], level);
            levels_[p].push_back(level);
        }
        if (levels_[p].empty())
            throw cRuntimeError("RicPolicySweepApp: empty '%s'", levelPars[p]);
    }

    std::string path = par("csvFile").stdstringValue();
    if (!path.empty()) {
        csv_.open(path);
        if (!csv_)
            throw cRuntimeError("RicPolicySweepApp: cannot open csvFile '%s'", path.c_str());
        // One row per DRB per period; see doc/fixes/2026-09-22-drl-dataset-per-direction-policy.md
        // for the meaning of every column. Delay/tput/PDR are 0 when the period had no samples
        // (check *_pkts): UL delay/PDR/pkts/pdb come from the UE-side observer, the rest from the gNB.
        // Policy columns are per mille of the cell's PRBs (RrmPolicy.h), as applied (clamped).
        csv_ << "run,t,ue,drb,gbr,delay_budget_ms,per,priority";
        for (const char *d : {"dl", "ul"})
            for (const char *when : {"", "prev_"})
                csv_ << ',' << d << '_' << when << "max_permille," << d << '_' << when << "min_permille,"
                     << d << '_' << when << "dedicated_permille";
        for (const char *d : {"dl", "ul"})
            csv_ << ',' << d << "_delay_ms," << d << "_pkts," << d << "_pdb_violations," << d << "_pdr_ppm,"
                 << d << "_tput_Bps," << d << "_vol_bytes," << d << "_buffer_bytes," << d << "_mean_buffer_bytes,"
                 << d << "_active_ttis," << d << "_cap_reduced_ttis," << d << "_cap_limited_ttis,"
                 << d << "_mean_share," << d << "_granted_bytes," << d << "_guaranteed_bytes," << d << "_prbs," << d << "_mean_cqi,"
                 << d << "_sinr_db," << d << "_bytes_per_prb," << d << "_hol_delay_ms," << d << "_mean_hol_delay_ms,"
                 << d << "_arrived_pkts," << d << "_arrived_bytes," << d << "_rx_pkts";
        // appended last (2026-09-29) so the columns before keep their positions
        csv_ << ",cell_dl_active_drbs,cell_ul_active_drbs,cell_dl_prbs,cell_ul_prbs,dl_jitter_ms,dl_delay_max_ms\n";
    }

    // SINR: the channel model emits measuredSinrDl/Ul on the UE-side channel model module; listen
    // at the network level (signals propagate up) and map the source to its UE.
    sinrDlSignal_ = registerSignal("measuredSinrDl");
    sinrUlSignal_ = registerSignal("measuredSinrUl");
    getSimulation()->getSystemModule()->subscribe(sinrDlSignal_, this);
    getSimulation()->getSystemModule()->subscribe(sinrUlSignal_, this);
    subscribed_ = true;

    timer_ = new cMessage("policySweepTimer");
    scheduleAt(simTime() + period_, timer_);
}

void RicPolicySweepApp::handleMessage(cMessage *msg)
{
    if (msg == applyTimer_) {
        applyFilePolicies();
        return;
    }
    if (msg != timer_)
        return;

    const std::map<DrbKey, DrbQosEntry> *qosMap = mac_->getDrbQosMap();
    std::map<DrbKey, RrmSchedStats> *schedStats = mac_->getRrmSchedStats();
    bool active = simTime() >= startTime_;

    if (qosMap != nullptr) {
        // Pass 1: cell-level aggregates of the period (contention context for every row)
        RrmSchedStats cell;
        unsigned int activeDrbs[2] = {0, 0};
        if (schedStats != nullptr) {
            for (const auto& [key, st] : *schedStats) {
                for (int d = 0; d < 2; d++) {
                    cell.dir[d].sumGrantedBlocks += st.dir[d].sumGrantedBlocks;
                    if (st.dir[d].activeTtis > 0)
                        activeDrbs[d]++;
                }
            }
        }

        // Pass 2: one row per DRB, then reset its counters and move its trajectories on
        std::vector<std::pair<DrbKey, std::vector<double>>> obs;  // mode POLICY
        for (const auto& [key, qos] : *qosMap) {
            UeStatsCollector *ueCollector = collector_->getUeCollector(key.getNodeId());
            if (ueCollector == nullptr)
                continue; // UE not (yet) attached to this cell

            DrbTrajectory& tr = trajectories_[key];
            if (active) {
                RrmSchedStats stats;
                if (schedStats != nullptr) {
                    auto it = schedStats->find(key);
                    if (it != schedStats->end())
                        stats = it->second;
                }
                logRow(key, qos, tr, ueCollector, stats, cell, activeDrbs);
                if (mode_ == Mode::POLICY) {
                    if (registered_.insert(key).second) {
                        std::ostringstream reg;
                        reg.precision(10);
                        reg << "REG " << num(key.getNodeId()) << ',' << num(key.getDrbId()) << ',' << qos.priorityLevel << ','
                            << (qos.gbr ? 1 : 0) << ',' << qos.delayBudgetMs << ',' << offeredBps(key.getNodeId());
                        sendLine(reg.str());
                    }
                    obs.emplace_back(key, measuredFeatures(key, stats, cell));
                }
            }

            // The counters are per period: always clear them, active or not
            observer_->resetStatsPerDrb(key);
            rlc_->resetDrbThroughput(key);
            if (schedStats != nullptr)
                schedStats->erase(key);
            if (ueCollector->getPacketFlowObserver() != nullptr)
                ueCollector->getPacketFlowObserver()->resetStatsPerDrb(key.getDrbId());

            if (active && mode_ != Mode::POLICY) {
                tr.previous = tr.applied;
                if (mode_ == Mode::SWEEP) {
                    for (int p = 0; p < 3; p++)
                        for (int d = 0; d < 2; d++)
                            advance(tr.t[p][d], levels_[p]);
                    RrmPolicy::Ratios *dirs[2] = {&tr.applied.dl, &tr.applied.ul};
                    for (int d = 0; d < 2; d++) {
                        *dirs[d] = {tr.t[1][d].value, tr.t[0][d].value, tr.t[2][d].value};
                        dirs[d]->normalize();
                    }
                    mac_->setRrmPolicy(key.getNodeId(), key.getDrbId(), tr.applied);
                }
                else if (mode_ == Mode::HEURISTIC && qos.gbr) {
                    tr.applied.dl = {20, 1000, 10};
                    mac_->setRrmPolicy(key.getNodeId(), key.getDrbId(), tr.applied);
                }
                else if (mode_ == Mode::FILE) {
                    auto decisions = filePolicies_.find(std::lround(simTime() / period_));
                    if (decisions == filePolicies_.end() || decisions->second.count(key) == 0)
                        throw cRuntimeError("RicPolicySweepApp: policyFile has no policy for t=%g ue=%d drb=%d",
                                            simTime().dbl(), (int)num(key.getNodeId()), (int)num(key.getDrbId()));
                    tr.applied.dl = decisions->second.at(key);
                    toApply_.emplace_back(key, tr.applied);
                }
                // NONE (and non-GBR under HEURISTIC): no policy at all, as QOS_PF
            }
        }

        // Mode POLICY: one request for all DRBs of the cell, then apply the DL decisions
        if (!obs.empty()) {
            for (const auto& [key, dl] : queryPolicy(obs)) {
                DrbTrajectory& tr = trajectories_[key];
                tr.previous = tr.applied;
                tr.applied.dl = dl;
                tr.applied.dl.normalize();
                mac_->setRrmPolicy(key.getNodeId(), key.getDrbId(), tr.applied);
            }
        }
    }

    if (!toApply_.empty()) {
        if (controlDelay_ > 0)
            scheduleAt(simTime() + controlDelay_, applyTimer_);
        else
            applyFilePolicies();
    }

    sinr_.clear();
    scheduleAt(simTime() + period_, timer_);
}

void RicPolicySweepApp::applyFilePolicies()
{
    for (const auto& [key, policy] : toApply_)
        mac_->setRrmPolicy(key.getNodeId(), key.getDrbId(), policy);
    toApply_.clear();
}

void RicPolicySweepApp::loadPolicyFile()
{
    controlDelay_ = par("controlDelay");
    if (controlDelay_ < 0 || controlDelay_ >= period_)
        throw cRuntimeError("RicPolicySweepApp: controlDelay must be in [0, reportingPeriod)");
    applyTimer_ = new cMessage("policyApplyTimer");

    std::string path = par("policyFile").stdstringValue();
    std::ifstream in(path);
    std::string line;
    const std::string header = "t,ue,drb,max,min,dedicated";
    bool ok = in && std::getline(in, line);
    const bool hasWeight = ok && line == header + ",weight";
    if (!ok || (line != header && !hasWeight))
        throw cRuntimeError("RicPolicySweepApp: cannot read policyFile '%s' or unexpected header", path.c_str());
    for (int n = 2; std::getline(in, line); n++) {
        double t;
        int ue, drb, max, min, dedicated;
        double weight = 1;
        char extra;
        if (hasWeight ? sscanf(line.c_str(), "%lf,%d,%d,%d,%d,%d,%lf%c", &t, &ue, &drb, &max, &min, &dedicated, &weight, &extra) != 7 || !(weight > 0)
                : sscanf(line.c_str(), "%lf,%d,%d,%d,%d,%d%c", &t, &ue, &drb, &max, &min, &dedicated, &extra) != 6)
            throw cRuntimeError("RicPolicySweepApp: %s:%d: bad line '%s'", path.c_str(), n, line.c_str());
        double k = t / period_.dbl();
        if (std::fabs(k - std::round(k)) > 1e-6)
            throw cRuntimeError("RicPolicySweepApp: %s:%d: t is not a multiple of reportingPeriod", path.c_str(), n);
        // Refused rather than clamped: what is logged as the action must be what the file asked for
        if (dedicated < 0 || dedicated > min || min > max || max > 1000)
            throw cRuntimeError("RicPolicySweepApp: %s:%d: need 0 <= dedicated <= min <= max <= 1000", path.c_str(), n);
        if (!filePolicies_[std::lround(k)].emplace(DrbKey(MacNodeId(ue), DrbId(drb)), RrmPolicy::Ratios{min, max, dedicated, weight}).second)
            throw cRuntimeError("RicPolicySweepApp: %s:%d: repeated (t, ue, drb)", path.c_str(), n);
    }
}

void RicPolicySweepApp::logRow(const DrbKey& key, const DrbQosEntry& qos, const DrbTrajectory& tr, UeStatsCollector *ueCollector,
                               const RrmSchedStats& stats, const RrmSchedStats& cell, const unsigned int activeDrbs[2])
{
    if (!csv_.is_open())
        return;

    PacketFlowObserverUe *ueObs = ueCollector->getPacketFlowObserver();
    DrbId drb = key.getDrbId();
    MacCid cid(key.getNodeId(), mac_->drbIdToLcid(drb));

    // Per-direction observations, index 0 = DL, 1 = UL
    double delay[2] = {observer_->getDelayStatsPerDrb(key), ueObs ? ueObs->getDelayStatsPerDrb(drb) : 0};
    unsigned long pkts[2] = {observer_->getDelayPktCountPerDrb(key), ueObs ? ueObs->getDelayPktCountPerDrb(drb) : 0};
    unsigned long pdbViol[2] = {observer_->getPdbViolationsPerDrb(key), ueObs ? ueObs->getPdbViolationsPerDrb(drb) : 0};
    double pdr[2] = {observer_->getDiscardedPktPerDrb(key), ueObs ? ueObs->getDiscardedPktPerDrb(drb) : 0};
    // DL: PDCP SDU bytes delivered in the period / period (burst-based throughput is always 0 with
    // NR RLC, see PacketFlowObserverEnb::deliveredBytesPerDrb_). UL: RLC throughput at the gNB.
    double tput[2] = {observer_->getDeliveredBytesPerDrb(key) / period_.dbl(), rlc_->getDrbThroughput(key)};
    uint64_t vol[2] = {observer_->getDataVolumePerDrb(key, DL) / 8, observer_->getDataVolumePerDrb(key, UL)};
    // UL buffer: the scheduler only sees one BSR per UE (lcid 0), which equals this DRB's
    // buffer only while each UE has a single DRB -- see the doc's UL BSR limitation.
    unsigned int buffer[2] = {mac_->getBufferOccupancy(cid, DL), mac_->getBufferOccupancy(cid, UL)};

    // New state metrics (2026-09-23). NaN = no sample in the period.
    const double noSample = std::numeric_limits<double>::quiet_NaN();
    auto sit = sinr_.find(key.getNodeId());
    double sinr[2] = {noSample, noSample};
    if (sit != sinr_.end())
        for (int d = 0; d < 2; d++)
            if (sit->second.n[d] > 0)
                sinr[d] = sit->second.sum[d] / sit->second.n[d];
    // Head-of-line delay at the end of the period: DL = gNB MAC buffer of this DRB, UL = the UE's
    // own MAC buffer of this DRB (what is waiting to be sent); noSample if the buffer is empty.
    simtime_t holDl = mac_->getHolTimestamp(cid);
    // The UE's NR MAC via the Binder: NrUeStatsCollector's macModule points at the (unused) LTE MAC.
    LteMacBase *ueMac = dynamic_cast<LteMacBase *>(binder_->getMacByNodeId(key.getNodeId()));
    simtime_t holUl = ueMac ? ueMac->getHolTimestampByLcid(mac_->drbIdToLcid(drb)) : SIMTIME_ZERO;
    double hol[2] = {holDl > 0 ? (NOW - holDl).dbl() * 1000 : noSample, holUl > 0 ? (NOW - holUl).dbl() * 1000 : noSample};
    // PDCP SDUs entering the transmitter and received at the receiver, for the packet loss rate:
    // DL = gNB -> UE, UL = UE -> gNB
    unsigned long arrived[2] = {observer_->getDlArrivedPktsPerDrb(key), ueObs ? ueObs->getUlArrivedPktsPerDrb(drb) : 0};
    uint64_t arrivedBytes[2] = {vol[0], ueObs ? ueObs->getUlArrivedBytesPerDrb(drb) : 0};
    unsigned long rx[2] = {ueObs ? ueObs->getDlRxPktsPerDrb(drb) : 0, observer_->getUlRxPktsPerDrb(key)};

    csv_ << getEnvir()->getConfigEx()->getActiveRunNumber() << ',' << simTime().dbl() << ','
         << num(key.getNodeId()) << ',' << num(drb) << ','
         << (qos.gbr ? 1 : 0) << ',' << qos.delayBudgetMs << ',' << qos.packetErrorRate << ',' << qos.priorityLevel;
    for (int d = 0; d < 2; d++)
        for (const RrmPolicy *p : {&tr.applied, &tr.previous}) {
            const auto& r = p->forDir(d == 0 ? DL : UL);
            csv_ << ',' << r.maxPermille << ',' << r.minPermille << ',' << r.dedicatedPermille;
        }
    for (int d = 0; d < 2; d++) {
        const auto& s = stats.dir[d];
        double n = s.activeTtis;
        csv_ << ',' << delay[d] << ',' << pkts[d] << ',' << pdbViol[d] << ',' << pdr[d] << ','
             << tput[d] << ',' << vol[d] << ',' << buffer[d] << ',' << (n ? s.sumBufferBytes / n : 0) << ','
             << s.activeTtis << ',' << s.capReducedTtis << ',' << s.capLimitedTtis << ','
             << (n ? s.sumShare / n : 0) << ',' << s.sumGrantedBytes << ',' << s.sumGuaranteedBytes << ',' << s.sumGrantedBlocks << ','
             << (n ? s.sumCqi / n : 0) << ','
             << sinr[d] << ',' << (n ? s.sumBytesPerPrb / n : noSample) << ',' << hol[d] << ','
             << (d == 0 && n ? s.sumHolDelay / n * 1000 : noSample) << ','
             << arrived[d] << ',' << arrivedBytes[d] << ',' << rx[d];
    }
    csv_ << ',' << activeDrbs[0] << ',' << activeDrbs[1] << ','
         << cell.dir[0].sumGrantedBlocks << ',' << cell.dir[1].sumGrantedBlocks << ','
         << observer_->getJitterPerDrb(key) << ',' << observer_->getMaxDelayPerDrb(key) << '\n';
}

void RicPolicySweepApp::advance(Trajectory& t, const std::vector<int>& levels)
{
    if (--t.holdLeft <= 0 || t.value < 0) {
        t.value = levels[intuniform(0, levels.size() - 1)];
        t.holdLeft = intuniform(minHold_, maxHold_);
    }
}

void RicPolicySweepApp::connectPolicyServer()
{
    std::string host = par("policyServerHost").stdstringValue();
    std::string port = std::to_string(par("policyServerPort").intValue());
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || res == nullptr)
        throw cRuntimeError("RicPolicySweepApp: cannot resolve policy server %s:%s", host.c_str(), port.c_str());
    for (addrinfo *a = res; a != nullptr && sock_ < 0; a = a->ai_next) {
        sock_ = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (sock_ >= 0 && ::connect(sock_, a->ai_addr, a->ai_addrlen) != 0) {
            ::close(sock_);
            sock_ = -1;
        }
    }
    freeaddrinfo(res);
    if (sock_ < 0)
        throw cRuntimeError("RicPolicySweepApp: cannot connect to the policy server at %s:%s "
                            "(start ml/serve_policy.py first)", host.c_str(), port.c_str());
    // Names/order of the values sent (REG;OBS); serve_policy.py picks what its model needs and refuses the
    // connection if something is missing
    sendLine("HELLO priority,gbr,delay_budget_ms,offered_Bps;"
             "dl_mean_cqi,dl_spectral_eff_bps_hz,dl_buffer_bytes,dl_delay_ms,dl_vol_bytes,cell_dl_prbs,"
             "dl_prbs,dl_bytes_per_prb");
    std::string reply = readLine();
    if (reply != "OK")
        throw cRuntimeError("RicPolicySweepApp: policy server refused the connection: %s", reply.c_str());
}

void RicPolicySweepApp::sendLine(const std::string& line)
{
    std::string msg = line + "\n";
    for (size_t sent = 0; sent < msg.size();) {
        ssize_t n = ::send(sock_, msg.data() + sent, msg.size() - sent, MSG_NOSIGNAL);
        if (n <= 0)
            throw cRuntimeError("RicPolicySweepApp: lost connection to the policy server");
        sent += n;
    }
}

std::string RicPolicySweepApp::readLine()
{
    size_t eol;
    while ((eol = sockBuf_.find('\n')) == std::string::npos) {
        char buf[4096];
        ssize_t n = ::recv(sock_, buf, sizeof(buf), 0);
        if (n <= 0)
            throw cRuntimeError("RicPolicySweepApp: lost connection to the policy server");
        sockBuf_.append(buf, n);
    }
    std::string line = sockBuf_.substr(0, eol);
    sockBuf_.erase(0, eol + 1);
    return line;
}

double RicPolicySweepApp::offeredBps(MacNodeId ue)
{
    cModule *app = binder_->getModuleByMacNodeId(ue)->getModuleByPath(("." + par("offeredRateApp").stdstringValue()).c_str());
    if (app == nullptr || !app->hasPar("packetSize") || !app->hasPar("samplingTime"))
        throw cRuntimeError("RicPolicySweepApp: UE %d has no '%s' with packetSize/samplingTime (offeredRateApp)",
                            num(ue), par("offeredRateApp").stringValue());
    const double ipUdpHeaderBytes = 28;
    return (app->par("packetSize").intValue() + ipUdpHeaderBytes) / app->par("samplingTime").doubleValue();
}

std::vector<double> RicPolicySweepApp::measuredFeatures(const DrbKey& key, const RrmSchedStats& stats, const RrmSchedStats& cell)
{
    // Same definitions as the CSV columns / prepare_rrm_dataset.py that the model was trained on
    const double noSample = std::numeric_limits<double>::quiet_NaN();
    const double prbHz = 180e3, ttiS = 1e-3;  // numerology 0
    const auto& s = stats.dir[0];
    MacCid cid(key.getNodeId(), mac_->drbIdToLcid(key.getDrbId()));
    double n = s.activeTtis;
    return {
        n ? s.sumCqi / n : 0,                                                                             // dl_mean_cqi
        s.sumGrantedBlocks > 0 ? s.sumGrantedBytes * 8 / (s.sumGrantedBlocks * prbHz * ttiS) : noSample, // dl_spectral_eff_bps_hz
        double(mac_->getBufferOccupancy(cid, DL)),                                                        // dl_buffer_bytes
        observer_->getDelayPktCountPerDrb(key) > 0 ? observer_->getDelayStatsPerDrb(key) : noSample,      // dl_delay_ms
        double(observer_->getDataVolumePerDrb(key, DL) / 8),                                              // dl_vol_bytes
        cell.dir[0].sumGrantedBlocks,                                                                     // cell_dl_prbs
        s.sumGrantedBlocks,                                                                               // dl_prbs
        n ? s.sumBytesPerPrb / n : noSample,                                                              // dl_bytes_per_prb
    };
}

std::map<DrbKey, RrmPolicy::Ratios> RicPolicySweepApp::queryPolicy(const std::vector<std::pair<DrbKey, std::vector<double>>>& obs)
{
    std::ostringstream req;
    req.precision(10);
    req << "OBS " << simTime().dbl() << ' ' << obs.size();
    for (const auto& [key, f] : obs) {
        req << '\n' << num(key.getNodeId()) << ',' << num(key.getDrbId());
        for (double v : f)
            if (std::isnan(v))
                req << ",nan";
            else
                req << ',' << v;
    }
    sendLine(req.str());

    std::map<DrbKey, RrmPolicy::Ratios> out;
    for (size_t i = 0; i < obs.size(); i++) {
        std::string line = readLine();
        int ue, drb, mx, mn, dd;
        if (std::sscanf(line.c_str(), "%d,%d,%d,%d,%d", &ue, &drb, &mx, &mn, &dd) != 5)
            throw cRuntimeError("RicPolicySweepApp: bad reply from the policy server: '%s'", line.c_str());
        out[DrbKey(MacNodeId(ue), DrbId(drb))] = {mn, mx, dd};
    }
    return out;
}

void RicPolicySweepApp::finish()
{
    if (sock_ >= 0) {
        sendLine("BYE");
        ::close(sock_);
        sock_ = -1;
    }
    unsubscribeAll();
    if (csv_.is_open())
        csv_.close();
}

} // namespace simu5g
