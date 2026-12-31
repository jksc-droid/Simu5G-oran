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
// Collects the radio network information of an eNodeB, which can
// be accessed by the ~RniService module of a ~MecHost. For example, this module
// provides information such as the utilization of Resource Blocks.
//
module BaseStationStatsCollector like IStatsCollector
{
    parameters:
        string collectorType = default("eNBStatsCollector");

        string macModule = default("^.cellularNic.mac");
        string cellInfoModule = default("^.cellinfo");
        string rlcUmModule = default("^.cellularNic.rlcMux");
        string packetFlowObserverModule = default("^.cellularNic.packetFlowObserver");

        bool movingAverage = default(false);

        // used to calculate l2meas as averages
        int prbUsagePeriods = default(15);
        int dataVolumePeriods = default(15);
        int activeUserPeriods = default(15); //10*100ms = 1s
        int discardRatePeriods = default(15);
        int tPutPeriods = default(15);

        // period duration for each l2 meas
        double prbUsagePeriod @unit(s) = default(0.01s); // TTI period
        double activeUserPeriod @unit(s) = default(0.1s);
        double dataVolumePeriod @unit(s) = default(0.5s);
        double delayPacketPeriod @unit(s) = default(0.05s);
        double discardRatePeriod @unit(s) = default(10s);
        double tPutPeriod @unit(s) = default(1s);

        @display("i=block/cogwheel");
        @class("BaseStationStatsCollector");

        // GBR/non-GBR cell-level L2 measures, same values the RNI Service reads
        // via get_*_{gbr,nongbr}_*_cell(), also recorded here so they land in
        // .sca/.vec.
        @signal[dlNonGbrPrbUsageCell];
        @statistic[dlNonGbrPrbUsageCell](title="DL non-GBR PRB usage"; unit="%"; source="dlNonGbrPrbUsageCell"; record=mean,vector);
        @signal[ulNonGbrPrbUsageCell];
        @statistic[ulNonGbrPrbUsageCell](title="UL non-GBR PRB usage"; unit="%"; source="ulNonGbrPrbUsageCell"; record=mean,vector);
        @signal[dlGbrPrbUsageCell];
        @statistic[dlGbrPrbUsageCell](title="DL GBR PRB usage"; unit="%"; source="dlGbrPrbUsageCell"; record=mean,vector);
        @signal[ulGbrPrbUsageCell];
        @statistic[ulGbrPrbUsageCell](title="UL GBR PRB usage"; unit="%"; source="ulGbrPrbUsageCell"; record=mean,vector);

        @signal[numberOfActiveUeDlNonGbrCell];
        @statistic[numberOfActiveUeDlNonGbrCell](title="Number of active DL non-GBR UEs"; source="numberOfActiveUeDlNonGbrCell"; record=mean,vector);
        @signal[numberOfActiveUeUlNonGbrCell];
        @statistic[numberOfActiveUeUlNonGbrCell](title="Number of active UL non-GBR UEs"; source="numberOfActiveUeUlNonGbrCell"; record=mean,vector);
        @signal[numberOfActiveUeDlGbrCell];
        @statistic[numberOfActiveUeDlGbrCell](title="Number of active DL GBR UEs"; source="numberOfActiveUeDlGbrCell"; record=mean,vector);
        @signal[numberOfActiveUeUlGbrCell];
        @statistic[numberOfActiveUeUlGbrCell](title="Number of active UL GBR UEs"; source="numberOfActiveUeUlGbrCell"; record=mean,vector);

        @signal[dlNonGbrPdrCell];
        @statistic[dlNonGbrPdrCell](title="DL non-GBR cell packet discard rate"; unit="ppm"; source="dlNonGbrPdrCell"; record=mean,vector);
        @signal[ulNonGbrPdrCell];
        @statistic[ulNonGbrPdrCell](title="UL non-GBR cell packet discard rate"; unit="ppm"; source="ulNonGbrPdrCell"; record=mean,vector);
        @signal[dlGbrPdrCell];
        @statistic[dlGbrPdrCell](title="DL GBR cell packet discard rate"; unit="ppm"; source="dlGbrPdrCell"; record=mean,vector);
        @signal[ulGbrPdrCell];
        @statistic[ulGbrPdrCell](title="UL GBR cell packet discard rate"; unit="ppm"; source="ulGbrPdrCell"; record=mean,vector);
}

