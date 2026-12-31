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

package simu5g.corenetwork.statsCollector;

//
// Collects the radio network information of a LTE User Equipment (UE), which can
// be accessed by the ~RniService module of a ~MecHost. For example, this module
// provides information such as packet delay and discard rate.
//
//
module UeStatsCollector like IStatsCollector
{
    parameters:
        string collectorType = default("ueStatsCollector");
        string binderModule = default("binder");
        string interfaceTableModule;
        string macModule = default("^.cellularNic.mac");
        // string pdcpModule = default("^.cellularNic.pdcp");
        string packetFlowObserverModule = default("^.cellularNic.packetFlowObserver");
        bool movingAverage = default(true);

        // time periods for measurements
        int dataVolumePeriods = default(15);
        int delayPacketPeriods = default(10);
        int discardRatePeriods = default(15);
        int tPutPeriods = default(15);

        int numberOfSamples = default(20);

        @display("i=block/cogwheel");
        @class("UeStatsCollector");

        // GBR/non-GBR L2 measures (see BaseStationStatsCollector::pushDrbGbrInfoToUe()
        // for how a UE's GBR/non-GBR bucket presence is determined). Same measure as
        // the RNI Service reads via get_*_{gbr,nongbr}_*_ue(), also recorded here so
        // it lands in .sca/.vec.
        @signal[dlNonGbrDelayUe];
        @statistic[dlNonGbrDelayUe](title="DL non-GBR packet delay"; unit="ms"; source="dlNonGbrDelayUe"; record=mean,vector);
        @signal[dlGbrDelayUe];
        @statistic[dlGbrDelayUe](title="DL GBR packet delay"; unit="ms"; source="dlGbrDelayUe"; record=mean,vector);
        @signal[ulNonGbrDelayUe];
        @statistic[ulNonGbrDelayUe](title="UL non-GBR packet delay"; unit="ms"; source="ulNonGbrDelayUe"; record=mean,vector);
        @signal[ulGbrDelayUe];
        @statistic[ulGbrDelayUe](title="UL GBR packet delay"; unit="ms"; source="ulGbrDelayUe"; record=mean,vector);

        @signal[dlNonGbrPdrUe];
        @statistic[dlNonGbrPdrUe](title="DL non-GBR packet discard rate"; unit="ppm"; source="dlNonGbrPdrUe"; record=mean,vector);
        @signal[dlGbrPdrUe];
        @statistic[dlGbrPdrUe](title="DL GBR packet discard rate"; unit="ppm"; source="dlGbrPdrUe"; record=mean,vector);
        @signal[ulNonGbrPdrUe];
        @statistic[ulNonGbrPdrUe](title="UL non-GBR packet discard rate"; unit="ppm"; source="ulNonGbrPdrUe"; record=mean,vector);
        @signal[ulGbrPdrUe];
        @statistic[ulGbrPdrUe](title="UL GBR packet discard rate"; unit="ppm"; source="ulGbrPdrUe"; record=mean,vector);

        @signal[dlNonGbrThroughputUe];
        @statistic[dlNonGbrThroughputUe](title="DL non-GBR scheduled throughput"; unit="Bps"; source="dlNonGbrThroughputUe"; record=mean,vector);
        @signal[dlGbrThroughputUe];
        @statistic[dlGbrThroughputUe](title="DL GBR scheduled throughput"; unit="Bps"; source="dlGbrThroughputUe"; record=mean,vector);
        @signal[ulNonGbrThroughputUe];
        @statistic[ulNonGbrThroughputUe](title="UL non-GBR scheduled throughput"; unit="Bps"; source="ulNonGbrThroughputUe"; record=mean,vector);
        @signal[ulGbrThroughputUe];
        @statistic[ulGbrThroughputUe](title="UL GBR scheduled throughput"; unit="Bps"; source="ulGbrThroughputUe"; record=mean,vector);

        @signal[dlNonGbrDataVolumeUe];
        @statistic[dlNonGbrDataVolumeUe](title="DL non-GBR PDCP data volume"; unit="B"; source="dlNonGbrDataVolumeUe"; record=mean,vector);
        @signal[dlGbrDataVolumeUe];
        @statistic[dlGbrDataVolumeUe](title="DL GBR PDCP data volume"; unit="B"; source="dlGbrDataVolumeUe"; record=mean,vector);
        @signal[ulNonGbrDataVolumeUe];
        @statistic[ulNonGbrDataVolumeUe](title="UL non-GBR PDCP data volume"; unit="B"; source="ulNonGbrDataVolumeUe"; record=mean,vector);
        @signal[ulGbrDataVolumeUe];
        @statistic[ulGbrDataVolumeUe](title="UL GBR PDCP data volume"; unit="B"; source="ulGbrDataVolumeUe"; record=mean,vector);

        // DRB QoS config (drbQosConfig) -- not a measurement, emitted whenever the
        // UE's GBR/non-GBR bucket config is (re-)pushed (attach/handover), so the
        // configured targets can be correlated against the observed values above.
        @signal[nonGbrDelayBudget];
        @statistic[nonGbrDelayBudget](title="non-GBR bucket configured delay budget"; unit="ms"; source="nonGbrDelayBudget"; record=last,vector);
        @signal[gbrDelayBudget];
        @statistic[gbrDelayBudget](title="GBR bucket configured delay budget"; unit="ms"; source="gbrDelayBudget"; record=last,vector);
        @signal[nonGbrPacketErrorRate];
        @statistic[nonGbrPacketErrorRate](title="non-GBR bucket configured packet error rate"; source="nonGbrPacketErrorRate"; record=last,vector);
        @signal[gbrPacketErrorRate];
        @statistic[gbrPacketErrorRate](title="GBR bucket configured packet error rate"; source="gbrPacketErrorRate"; record=last,vector);
        @signal[nonGbrPriorityLevel];
        @statistic[nonGbrPriorityLevel](title="non-GBR bucket configured priority level"; source="nonGbrPriorityLevel"; record=last,vector);
        @signal[gbrPriorityLevel];
        @statistic[gbrPriorityLevel](title="GBR bucket configured priority level"; source="gbrPriorityLevel"; record=last,vector);
}

