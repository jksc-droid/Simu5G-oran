//
// E2AgentApp
//
// Implements the E2 Node side of the O-RAN E2 interface for a Simu5G
// gNB, linking directly against the e2sim library (E2AP/SCTP + E2SM-KPM)
// so that the simulated gNB can perform the E2 Setup procedure against a
// real Near-RT RIC and periodically send RIC Indication messages
// (E2SM-KPM Style 1, cell-level PRB usage) carrying KPIs already computed
// by the BaseStationStatsCollector (requires hasRniSupport = true on the gNB).
//
// The module owns a real (non-simulated) SCTP socket toward the RIC and
// must run under a real-time scheduler (scheduler-class =
// "inet::RealTimeScheduler" in the ini file), since it participates in a
// live E2AP session with real protocol timers.
//

package simu5g.apps.e2agent;

simple E2AgentApp
{
    parameters:
        // Near-RT RIC E2 Termination endpoint
        string ricAddress = default("127.0.0.1");
        int ricPort = default(36421);
        int localPort = default(36422);

        // E2 Node identity (GlobalE2node-gNB-ID)
        // gnbId: exactly 8 hex chars (4 bytes), matching e2sim's setup-request encoder
        string gnbId = default("00000000");
        // plmnId: 5 or 6 digits (MCC[3] + MNC[2 or 3]), e.g. "00101"
        string plmnId = default("00101");

        // Path (from the gNB compound module) to the sibling BaseStationStatsCollector
        // instance used as the source of E2SM-KPM measurements.
        string statsCollectorModule = default("^.collector");

        // Path (from the gNB compound module) to the sibling NR MAC module
        // (LteMacEnbD2D) used to apply RIC CONTROL per-UE RRM policies
        // (see RicManagedScheduler -- requires schedulingDiscipline*
        // = "RIC_MANAGED" to actually take effect on scheduling).
        string macModule = default("^.cellularNic.mac");

        // Path (from the gNB compound module) to the sibling NrSdap module,
        // used to read each UE's default-DRB QFI for E2SM-KPM Style 2.
        // sdap is a conditional submodule (hasSdap in NrNicEnb.ned); when
        // absent this path simply resolves to nothing and QFI reporting is
        // skipped (see E2AgentApp::initialize()).
        string sdapModule = default("^.cellularNic.sdap");

        // Period between RIC Indication reports once a KPM subscription is active
        double reportingPeriod @unit(s) = default(1s);

        // Lock-step with the xApp, for the "cell DRB table" report (KPM_BRIDGE_STYLE_CELL_DRB):
        // the simulation stops at time 0 until the RIC subscribes, and after each report until the
        // RIC CONTROL of every reported DRB has arrived. No decision is lost or late, whatever the
        // simulation speed, and runs are repeatable. It needs no RealTimeScheduler, which never reads
        // the socket while the simulation is slower than real time.
        bool lockstep = default(false);
        // Lock-step only: simulated latency of the control loop (measurement -> E2 -> xApp -> E2 -> gNB).
        // The simulation keeps running for this long after a report and then applies the policies of all
        // DRBs at once, stopping only if one has not arrived yet. Must be shorter than reportingPeriod.
        double controlDelay @unit(s) = default(0s);
        // Real time to wait in each of those stops before aborting the run.
        double lockstepTimeout @unit(s) = default(120s);

        // Sources of the per-DRB measurements (cell DRB table only). Its counters are per period and
        // are cleared by RicPolicySweepApp, so hasPolicySweep must be on (mode "none") with the same
        // reportingPeriod.
        string packetFlowObserverModule = default("^.cellularNic.packetFlowObserver");
        string policySweepModule = default("^.policySweep");

        // CSV with every per-DRB policy received by RIC CONTROL; empty = do not write
        string policyLogFile = default("");

        @display("i=block/wrxtx");
}
