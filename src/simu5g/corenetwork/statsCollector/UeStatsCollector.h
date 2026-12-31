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

#ifndef _LTE_UESTATSCOLLECTOR_H_
#define _LTE_UESTATSCOLLECTOR_H_

#include <inet/common/ModuleRefByPar.h>

#include "simu5g/common/LteCommon.h"
#include "simu5g/mec/utils/MecCommon.h"
#include "simu5g/corenetwork/statsCollector/L2Measures/L2MeasBase.h"
#include <string>
#include "simu5g/corenetwork/statsCollector/UeStatsCollector.h"
#include "simu5g/stack/mac/LteMacBase.h"
#include "simu5g/stack/packetFlowObserver/PacketFlowObserverUe.h"
// #include "simu5g/stack/pdcp/LtePdcp.h"

namespace simu5g {

using namespace inet;

/**
 * The UeStatsCollector retrieves some L2 measures used for the RNI service of
 * the MEC framework. In particular, it retrieves packet delays and discard rates.
 *
 * It is managed by the eNodeBStatsCollector modules. The latter has timers that
 * periodically calculate the measures.
 *
 */
class UeStatsCollector : public cSimpleModule
{
  private:

    std::string collectorType_; // ueCollectorStatsCollector or NRueCollectorStatsCollector

    // Used by the RNI service
    mec::AssociateId associateId_;

    // LTE Nic layers
    inet::ModuleRefByPar<LteMacBase> mac_;
    inet::ModuleRefByPar<PacketFlowObserverUe> packetFlowObserver_;

    // packet delay
    L2MeasBase ul_nongbr_delay_ue;
    L2MeasBase dl_nongbr_delay_ue;
    L2MeasBase ul_gbr_delay_ue;
    L2MeasBase dl_gbr_delay_ue;
    // packet discard rate
    L2MeasBase ul_nongbr_pdr_ue;
    L2MeasBase dl_nongbr_pdr_ue;
    L2MeasBase ul_gbr_pdr_ue;
    L2MeasBase dl_gbr_pdr_ue;
    // scheduled throughput
    L2MeasBase ul_nongbr_throughput_ue;
    L2MeasBase dl_nongbr_throughput_ue;
    L2MeasBase ul_gbr_throughput_ue;
    L2MeasBase dl_gbr_throughput_ue;
    // data volume
    L2MeasBase ul_nongbr_data_volume_ue;
    L2MeasBase dl_nongbr_data_volume_ue;
    L2MeasBase ul_gbr_data_volume_ue;
    L2MeasBase dl_gbr_data_volume_ue;

    // OMNeT++ signals -- so these L2 measures (pull-only API otherwise, read by
    // the RNI Service/E2AgentApp) also land in the .sca/.vec result files.
    // Registered once at file scope (see .cc); NED @statistic declarations in
    // UeStatsCollector.ned decide how each is recorded.
    static simsignal_t dlNonGbrDelayUeSignal_;
    static simsignal_t dlGbrDelayUeSignal_;
    static simsignal_t ulNonGbrDelayUeSignal_;
    static simsignal_t ulGbrDelayUeSignal_;
    static simsignal_t dlNonGbrPdrUeSignal_;
    static simsignal_t dlGbrPdrUeSignal_;
    static simsignal_t ulNonGbrPdrUeSignal_;
    static simsignal_t ulGbrPdrUeSignal_;
    static simsignal_t dlNonGbrThroughputUeSignal_;
    static simsignal_t dlGbrThroughputUeSignal_;
    static simsignal_t ulNonGbrThroughputUeSignal_;
    static simsignal_t ulGbrThroughputUeSignal_;
    static simsignal_t dlNonGbrDataVolumeUeSignal_;
    static simsignal_t dlGbrDataVolumeUeSignal_;
    static simsignal_t ulNonGbrDataVolumeUeSignal_;
    static simsignal_t ulGbrDataVolumeUeSignal_;
    // DRB QoS config (drbQosConfig), emitted whenever setDrbQosConfig() is
    // called (attach/handover) -- not a measurement, but useful to correlate
    // configured targets against the observed values above in the same result
    // file.
    static simsignal_t nonGbrDelayBudgetSignal_;
    static simsignal_t gbrDelayBudgetSignal_;
    static simsignal_t nonGbrPacketErrorRateSignal_;
    static simsignal_t gbrPacketErrorRateSignal_;
    static simsignal_t nonGbrPriorityLevelSignal_;
    static simsignal_t gbrPriorityLevelSignal_;

    // Whether this UE has at least one GBR / non-GBR DRB configured (drbQosConfig),
    // pushed by BaseStationStatsCollector::addUeCollector() on attach and handover.
    // Drives the -1 sentinel of every get_*_gbr_*/get_*_nongbr_* getter below: -1
    // means "this UE has no DRB of that type", not "no traffic this period" (that
    // case returns 0, same ambiguity the code already had before this flag existed).
    bool hasGbrDrb_ = false;
    bool hasNonGbrDrb_ = true; // default: no drbQosConfig at all -> everything is non-GBR

    bool handover_ = false;

  public:

    // methods to update L2 measures

    // packet delay
    void add_ul_nongbr_delay_ue();
    void add_ul_gbr_delay_ue();
    void add_dl_nongbr_delay_ue(double value); // called by the eNodeBCollector
    void add_dl_gbr_delay_ue(double value); // called by the eNodeBCollector

    // packet discard rate
    void add_ul_nongbr_pdr_ue();
    void add_ul_gbr_pdr_ue();
    void add_dl_nongbr_pdr_ue(double value); // called by the eNodeBCollector
    void add_dl_gbr_pdr_ue(double value); // called by the eNodeBCollector

    // throughput
    void add_ul_nongbr_throughput_ue(double value);
    void add_ul_gbr_throughput_ue(double value);
    void add_dl_nongbr_throughput_ue(double value);
    void add_dl_gbr_throughput_ue(double value); // called by the eNodeBCollector

    // PDPC bytes. UL data volume is observed at the eNB (PacketFlowObserverEnb::
    // receivedPdcpSdu), so its GBR split is available already; UL delay/pdr are
    // observed locally at the UE (PacketFlowObserverUe) and are not split yet.
    void add_ul_nongbr_data_volume_ue(unsigned int value); // called by the eNodeBCollector
    void add_dl_nongbr_data_volume_ue(unsigned int value); // called by the eNodeBCollector
    void add_ul_gbr_data_volume_ue(unsigned int value); // called by the eNodeBCollector
    void add_dl_gbr_data_volume_ue(unsigned int value); // called by the eNodeBCollector

    // Whether this UE has at least one GBR / non-GBR DRB configured; see hasGbrDrb_.
    void setDrbGbrPresence(bool hasGbr, bool hasNonGbr)
    {
        hasGbrDrb_ = hasGbr;
        hasNonGbrDrb_ = hasNonGbr;
    }

    // Representative QoS config (delayBudget/per/priority) of this UE's GBR or
    // non-GBR bucket -- "representative" because a UE can have more than one DRB
    // of the same class (see BaseStationStatsCollector::pushDrbGbrInfoToUe()),
    // in which case this is just the last one found, not an aggregate. Emits the
    // three config signals above; a no-op call (bucket not present) is simply
    // not made by the caller.
    void setDrbQosConfig(bool gbr, double delayBudgetMs, double packetErrorRate, int priorityLevel);

    // Per-local-DRB GBR classification, forwarded to PacketFlowObserverUe; see
    // PacketFlowObserverUe::setDrbGbrMap().
    void setDrbGbrMap(const std::map<DrbId, bool>& m)
    {
        if (packetFlowObserver_ != nullptr)
            packetFlowObserver_->setDrbGbrMap(m);
    }

    // Per-local-DRB delay budget (ms), forwarded to PacketFlowObserverUe for its PDB-violation counters.
    void setDrbDelayBudgetMap(const std::map<DrbId, double>& m)
    {
        if (packetFlowObserver_ != nullptr)
            packetFlowObserver_->setDrbDelayBudgetMap(m);
    }

    // The UE-side observer (nullptr if none), for per-DRB reads (see PacketFlowObserverUe::get*PerDrb()).
    PacketFlowObserverUe *getPacketFlowObserver() { return packetFlowObserver_.get(); }
    LteMacBase *getMac() { return mac_.get(); }

    void resetDelayCounter(); // reset structures to calculate the measures

    /* this method is used by the eNodeBStatsCollector to calculate
     * packet discard rate per cell
     */
    DiscardedPkts getULDiscardedPkt(bool gbr);

    // getters to retrieve L2 measures (e.g. from RNI service)

    // packet delay getters
    int get_ul_nongbr_delay_ue();
    int get_dl_nongbr_delay_ue();

    // packet discard rate getters
    int get_ul_nongbr_pdr_ue();
    int get_dl_nongbr_pdr_ue();

    // throughput getters
    int get_ul_nongbr_throughput_ue();
    int get_dl_nongbr_throughput_ue();

    // PDPC bytes getters
    int get_ul_nongbr_data_volume_ue();
    int get_dl_nongbr_data_volume_ue();

    /* getters for GBR (Guaranteed Bit Rate) L2 measures. Every getter returns -1
     * when this UE has no GBR DRB at all (hasGbrDrb_ == false), not just when
     * there is no traffic this period (that case is 0).
     */
    int get_dl_gbr_delay_ue();
    int get_ul_gbr_delay_ue();

    int get_dl_gbr_pdr_ue();
    int get_ul_gbr_pdr_ue();

    int get_dl_gbr_throughput_ue();
    int get_ul_gbr_throughput_ue();

    int get_dl_gbr_data_volume_ue();
    int get_ul_gbr_data_volume_ue();

    void resetStats();

    void setHandover(bool value)
    {
        handover_ = value;
    }

    mec::AssociateId getAssociateId() const
    {
        return associateId_;
    }

  protected:
    void initialize(int stages) override;
    int numInitStages() const override { return inet::NUM_INIT_STAGES; }
    void handleMessage(cMessage *msg) override {}
};

} //namespace

#endif //_LTE_ENOBSTATSCOLLECTOR_H_
