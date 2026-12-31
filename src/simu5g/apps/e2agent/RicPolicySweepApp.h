//
//                  Simu5G
//
// RicPolicySweepApp: offline dataset collector for the DRL RRM project.
// See RicPolicySweepApp.ned.
//

#ifndef _SIMU5G_RICPOLICYSWEEPAPP_H_
#define _SIMU5G_RICPOLICYSWEEPAPP_H_

#include <omnetpp.h>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "simu5g/corenetwork/statsCollector/BaseStationStatsCollector.h"
#include "simu5g/stack/mac/LteMacEnbD2D.h"
#include "simu5g/stack/packetFlowObserver/PacketFlowObserverEnb.h"
#include "simu5g/stack/rlc/RlcMux.h"
#include "simu5g/common/binder/Binder.h"

namespace simu5g {

using namespace omnetpp;

class RicPolicySweepApp : public cSimpleModule, public cListener
{
  private:
    // Trajectory state of one DRB's maxPrbRatio in one direction
    struct Trajectory {
        int value = -1;      // current drawn level (-1 = not drawn yet)
        int holdLeft = 0;    // periods left before drawing a new level
    };
    // One trajectory per policy parameter and direction: [param][dir], param 0 = max, 1 = min,
    // 2 = dedicated; dir 0 = DL, 1 = UL (same convention as RrmSchedStats)
    struct DrbTrajectory {
        Trajectory t[3][2];
        RrmPolicy applied;   // policy in force during the period being closed (after clamping)
        RrmPolicy previous;  // policy in force during the period before that
    };

    BaseStationStatsCollector *collector_ = nullptr;
    LteMacEnbD2D *mac_ = nullptr;
    RlcMux *rlc_ = nullptr;
    PacketFlowObserverEnb *observer_ = nullptr;
    Binder *binder_ = nullptr;

    simtime_t period_;
    simtime_t startTime_;
    std::vector<int> levels_[3];  // per parameter: max, min, dedicated
    int minHold_ = 1, maxHold_ = 1;

    std::map<DrbKey, DrbTrajectory> trajectories_;

    enum class Mode { SWEEP, NONE, HEURISTIC, POLICY, FILE };
    Mode mode_ = Mode::SWEEP;
    // mode FILE: decisions by period number (t / reportingPeriod), and those waiting for controlDelay_
    std::map<long, std::map<DrbKey, RrmPolicy::Ratios>> filePolicies_;
    std::vector<std::pair<DrbKey, RrmPolicy>> toApply_;
    simtime_t controlDelay_;
    cMessage *applyTimer_ = nullptr;
    void loadPolicyFile();
    void applyFilePolicies();
    // mode POLICY: connection to serve_policy.py and the DRBs already registered with it
    int sock_ = -1;
    std::string sockBuf_;
    std::set<DrbKey> registered_;
    void connectPolicyServer();
    void sendLine(const std::string& line);
    std::string readLine();
    double offeredBps(MacNodeId ue);
    // Measured DL values of the period that just ended, in the order announced in HELLO
    std::vector<double> measuredFeatures(const DrbKey& key, const RrmSchedStats& stats, const RrmSchedStats& cell);
    // Sends the observations, returns the DL policy per DRB
    std::map<DrbKey, RrmPolicy::Ratios> queryPolicy(const std::vector<std::pair<DrbKey, std::vector<double>>>& obs);

    // SINR per UE and direction (index 0 = DL, 1 = UL), accumulated over the period from the
    // channel model's measuredSinrDl/Ul signals (emitted on each CQI feedback, UE-side module)
    struct SinrAcc { double sum[2] = {0, 0}; unsigned long n[2] = {0, 0}; };
    std::map<MacNodeId, SinrAcc> sinr_;
    std::map<const cComponent *, MacNodeId> sinrSourceUe_;  // cache: emitting module -> UE
    simsignal_t sinrDlSignal_ = -1, sinrUlSignal_ = -1;
    bool subscribed_ = false;
    MacNodeId ueIdOf(const cComponent *src);
    void unsubscribeAll();
    std::ofstream csv_;
    cMessage *timer_ = nullptr;

    void logRow(const DrbKey& key, const DrbQosEntry& qos, const DrbTrajectory& tr, UeStatsCollector *ueCollector,
                const RrmSchedStats& stats, const RrmSchedStats& cell, const unsigned int activeDrbs[2]);
    void advance(Trajectory& t, const std::vector<int>& levels);

  public:
    ~RicPolicySweepApp() override;

  protected:
    int numInitStages() const override { return inet::INITSTAGE_LAST + 1; }
    void initialize(int stage) override;
    void handleMessage(cMessage *msg) override;
    void finish() override;

    void receiveSignal(cComponent *source, simsignal_t signalID, double value, cObject *details) override;
};

} // namespace simu5g

#endif
