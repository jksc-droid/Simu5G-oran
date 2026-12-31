//
// RicPolicySweepApp
//
// Offline dataset collector for the DRL RRM project: no E2/SCTP/RIC involved
// (unlike ~E2AgentApp), so it runs under the default sequential scheduler.
// Every `reportingPeriod` it (a) writes one CSV row per DRB with the L2
// measures observed during the period that just ended, together with the
// maxPrbRatio that was in force during it, and then (b) draws a new
// max/min/dedicated PRB share per direction for each DRB (piecewise-constant
// random trajectories, independent per DRB, per parameter and per direction) and applies it through LteMacEnbD2D::setRrmPolicy(ue,
// drb, ...) -- the same per-DRB policy RicManagedScheduler enforces.
// Requires the gNB's scheduling discipline to be "RIC_MANAGED" and
// hasRniSupport = true.
//

package simu5g.apps.e2agent;

simple RicPolicySweepApp
{
    parameters:
        // Sibling modules, paths from the gNB compound module
        string statsCollectorModule = default("^.collector");
        string macModule = default("^.cellularNic.mac");
        string rlcMuxModule = default("^.cellularNic.rlcMux");
        string packetFlowObserverModule = default("^.cellularNic.packetFlowObserver");
        string binderModule = default("binder");  // to reach each UE's own (NR) MAC, for the UL head-of-line delay

        // What decides each DRB's DL/UL policy every period:
        //   "sweep":     random piecewise-constant trajectories (dataset collection, see below);
        //   "none":      no policy (same as QOS_PF), baseline;
        //   "heuristic": GBR DRBs get DL min 20, dedicated 10 per mille; non-GBR no policy;
        //   "policy":    the trained model (Simu5G/simulations/nr/e2demo/ml/serve_policy.py) over TCP,
        //                DL only (UL without policy, as in training);
        //   "file":      policies prepared beforehand (policyFile), so that they can be coordinated among
        //                the DRBs of the cell (dataset collection, DL only).
        string mode = default("sweep");
        string policyServerHost = default("127.0.0.1");
        int policyServerPort = default(5555);
        // mode "policy": the UE application whose packetSize/samplingTime give the DRB's offered rate
        // (offered_Bps = (packetSize + 28 B IP/UDP) / samplingTime, as in prepare_rrm_dataset.py)
        string offeredRateApp = default("app[0]");

        // mode "file": CSV with header "t,ue,drb,max,min,dedicated" (per mille). The line of time t (a
        // multiple of reportingPeriod) is the decision taken with the metrics of the row logged at t; it
        // comes into force controlDelay later, as E2AgentApp.controlDelay does for an xApp. Every DRB
        // needs a line for every reported period, otherwise the run stops with an error.
        // Optional last column "weight" (default 1): multiplies the PF score, only in ricSharingMode = PF.
        string policyFile = default("");
        double controlDelay @unit(s) = default(0s);

        double reportingPeriod @unit(s) = default(1s);

        // No policy is applied (and no row logged) before this time, so start-up
        // transients (attach, first bursts) stay out of the dataset.
        double startTime @unit(s) = default(5s);

        // Levels (PER MILLE of the cell's PRBs, 0-1000, comma separated) that each trajectory draws
        // from, uniformly. Every DRB has 6 independent trajectories: {max, min, dedicated} x {DL, UL}
        // (RrmPolicy.h semantics); the applied policy is clamped to dedicated <= min <= max.
        // With ~50 DRBs the fair share per DRB is ~20 per mille, hence the ranges below.
        string maxLevels = default("5,10,20,40,80,160,1000");
        string minLevels = default("0,0,0,5,10,20,40");
        string dedicatedLevels = default("0,0,0,0,5,10,20");
        // A drawn level is held for a random number of periods in [min, max].
        int minHoldPeriods = default(5);
        int maxHoldPeriods = default(20);

        // Output CSV; empty = do not write. In an ini file:
        // **.csvFile = "${resultdir}/rrm_dataset_${runnumber}.csv"
        string csvFile = default("");

        @display("i=block/control");
}
