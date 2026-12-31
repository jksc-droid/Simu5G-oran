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

#include "simu5g/corenetwork/statsCollector/BaseStationStatsCollector.h"
#include "simu5g/corenetwork/statsCollector/UeStatsCollector.h"
#include "simu5g/stack/packetFlowObserver/PacketFlowObserverEnb.h"
#include "simu5g/stack/mac/LteMacEnb.h"
#include <string>

namespace simu5g {

using namespace omnetpp;

Define_Module(BaseStationStatsCollector);

simsignal_t BaseStationStatsCollector::dlNonGbrPrbUsageCellSignal_ = cComponent::registerSignal("dlNonGbrPrbUsageCell");
simsignal_t BaseStationStatsCollector::ulNonGbrPrbUsageCellSignal_ = cComponent::registerSignal("ulNonGbrPrbUsageCell");
simsignal_t BaseStationStatsCollector::dlGbrPrbUsageCellSignal_ = cComponent::registerSignal("dlGbrPrbUsageCell");
simsignal_t BaseStationStatsCollector::ulGbrPrbUsageCellSignal_ = cComponent::registerSignal("ulGbrPrbUsageCell");
simsignal_t BaseStationStatsCollector::numberOfActiveUeDlNonGbrCellSignal_ = cComponent::registerSignal("numberOfActiveUeDlNonGbrCell");
simsignal_t BaseStationStatsCollector::numberOfActiveUeUlNonGbrCellSignal_ = cComponent::registerSignal("numberOfActiveUeUlNonGbrCell");
simsignal_t BaseStationStatsCollector::numberOfActiveUeDlGbrCellSignal_ = cComponent::registerSignal("numberOfActiveUeDlGbrCell");
simsignal_t BaseStationStatsCollector::numberOfActiveUeUlGbrCellSignal_ = cComponent::registerSignal("numberOfActiveUeUlGbrCell");
simsignal_t BaseStationStatsCollector::dlNonGbrPdrCellSignal_ = cComponent::registerSignal("dlNonGbrPdrCell");
simsignal_t BaseStationStatsCollector::ulNonGbrPdrCellSignal_ = cComponent::registerSignal("ulNonGbrPdrCell");
simsignal_t BaseStationStatsCollector::dlGbrPdrCellSignal_ = cComponent::registerSignal("dlGbrPdrCell");
simsignal_t BaseStationStatsCollector::ulGbrPdrCellSignal_ = cComponent::registerSignal("ulGbrPdrCell");

BaseStationStatsCollector::~BaseStationStatsCollector()
{
    cancelAndDelete(pdcpBytes_);
    cancelAndDelete(prbUsage_);
    cancelAndDelete(discardRate_);
    cancelAndDelete(activeUsers_);
    cancelAndDelete(packetDelay_);
    cancelAndDelete(tPut_);
}

void BaseStationStatsCollector::initialize(int stage)
{
    if (stage == inet::INITSTAGE_APPLICATION_LAYER) {
        collectorType_ = par("collectorType").stringValue();
        cModule *node = getContainingNode(this);
        ecgi_.plmn.mcc = node->par("mcc").stdstringValue();
        ecgi_.plmn.mnc = node->par("mnc").stdstringValue();

        mac_.reference(this, "macModule", true);
        rlc_.reference(this, "rlcUmModule", false);
        if (!rlc_) {
            throw cRuntimeError("%s::initialize - eNodeB statistic collector only works with RLC in UM mode", collectorType_.c_str());
        }

        // Catch up any UE added via addUeCollector() before mac_ was bound: UEs
        // attach (and call Binder::addUeCollectorToEnodeB -> addUeCollector) as
        // early as INITSTAGE_NETWORK_LAYER, well before this module's own
        // INITSTAGE_APPLICATION_LAYER runs -- addUeCollector() skips the GBR
        // presence push when mac_ isn't bound yet (see below), so it is done here
        // instead, once, for every UE already registered.
        for (auto const& [ueId, ueCollector] : ueCollectors_)
            pushDrbGbrInfoToUe(ueId, ueCollector);

        packetFlowObserver_.reference(this, "packetFlowObserverModule", true);
        cellInfo_.reference(this, "cellInfoModule", true);

        ecgi_.cellId = cellInfo_->getMacCellId(); // at least stage 2

        dl_total_prb_usage_cell.init("dl_total_prb_usage_cell", par("prbUsagePeriods"), par("movingAverage"));
        ul_total_prb_usage_cell.init("ul_total_prb_usage_cell", par("prbUsagePeriods"), par("movingAverage"));
        dl_nongbr_prb_usage_cell.init("dl_nongbr_prb_usage_cell", par("prbUsagePeriods"), par("movingAverage"));
        ul_nongbr_prb_usage_cell.init("ul_nongbr_prb_usage_cell", par("prbUsagePeriods"), par("movingAverage"));
        dl_gbr_prb_usage_cell.init("dl_gbr_prb_usage_cell", par("prbUsagePeriods"), par("movingAverage"));
        ul_gbr_prb_usage_cell.init("ul_gbr_prb_usage_cell", par("prbUsagePeriods"), par("movingAverage"));

        number_of_active_ue_dl_nongbr_cell.init("number_of_active_ue_dl_nongbr_cell", par("activeUserPeriods"), false);
        number_of_active_ue_ul_nongbr_cell.init("number_of_active_ue_ul_nongbr_cell", par("activeUserPeriods"), false);
        number_of_active_ue_dl_gbr_cell.init("number_of_active_ue_dl_gbr_cell", par("activeUserPeriods"), false);
        number_of_active_ue_ul_gbr_cell.init("number_of_active_ue_ul_gbr_cell", par("activeUserPeriods"), false);

        dl_nongbr_pdr_cell.init("dl_nongbr_pdr_cell", par("discardRatePeriods"), false);
        ul_nongbr_pdr_cell.init("ul_nongbr_pdr_cell", par("discardRatePeriods"), false);
        dl_gbr_pdr_cell.init("dl_gbr_pdr_cell", par("discardRatePeriods"), false);
        ul_gbr_pdr_cell.init("ul_gbr_pdr_cell", par("discardRatePeriods"), false);

        // setup timers
        prbUsage_ = new cMessage("prbUsage_");
        activeUsers_ = new cMessage("activeUsers_");
        discardRate_ = new cMessage("discardRate_");
        packetDelay_ = new cMessage("packetDelay_");
        pdcpBytes_ = new cMessage("pdcpBytes_");
        tPut_ = new cMessage("tPut_");

        prbUsagePeriod_ = par("prbUsagePeriod");
        activeUsersPeriod_ = par("activeUserPeriod");
        discardRatePeriod_ = par("discardRatePeriod");
        delayPacketPeriod_ = par("delayPacketPeriod");
        dataVolumePeriod_ = par("dataVolumePeriod");
        tPutPeriod_ = par("tPutPeriod");

        // start scheduling the l2 measurement
        // schedule only stats not using packetFlowObserver

        scheduleAt(NOW + prbUsagePeriod_, prbUsage_);
        scheduleAt(NOW + activeUsersPeriod_, activeUsers_);
        if (packetFlowObserver_ != nullptr) {
            scheduleAt(NOW + dataVolumePeriod_, pdcpBytes_);
            scheduleAt(NOW + discardRatePeriod_, discardRate_);
            scheduleAt(NOW + delayPacketPeriod_, packetDelay_);
            scheduleAt(NOW + tPutPeriod_, tPut_);
        }
    }
    else if (stage == inet::INITSTAGE_LAST) {
        // Re-push the GBR/non-GBR DRB map to every UE already registered: the
        // catch-up done above (INITSTAGE_APPLICATION_LAYER) can itself run before
        // a given UE's own UeStatsCollector has bound its PacketFlowObserverUe
        // reference (both modules process that same stage, in no guaranteed
        // relative order), in which case UeStatsCollector::setDrbGbrMap() silently
        // no-ops. INITSTAGE_LAST is strictly after every module's
        // INITSTAGE_APPLICATION_LAYER, so this pass is guaranteed to land.
        for (auto const& [ueId, ueCollector] : ueCollectors_)
            pushDrbGbrInfoToUe(ueId, ueCollector);
    }
}

void BaseStationStatsCollector::handleMessage(cMessage *msg)
{
    if (msg->isSelfMessage()) {
        EV << collectorType_ << "::handleMessage - get " << msg->getName() << " statistics" << endl;

        if (msg == prbUsage_) {
            add_dl_total_prb_usage_cell();
            add_ul_total_prb_usage_cell();
            add_dl_nongbr_prb_usage_cell();
            add_ul_nongbr_prb_usage_cell();
            add_dl_gbr_prb_usage_cell();
            add_ul_gbr_prb_usage_cell();
            scheduleAt(NOW + prbUsagePeriod_, prbUsage_);
        }
        else if (msg == activeUsers_) {
            add_number_of_active_ue_dl_nongbr_cell();
            add_number_of_active_ue_ul_nongbr_cell();
            add_number_of_active_ue_dl_gbr_cell();
            add_number_of_active_ue_ul_gbr_cell();
            scheduleAt(NOW + activeUsersPeriod_, activeUsers_);
        }
        else if (msg == tPut_) {
            add_dl_nongbr_throughput_ue_perUser();
            add_ul_nongbr_throughput_ue_perUser();
            add_dl_gbr_throughput_ue_perUser();
            add_ul_gbr_throughput_ue_perUser();
            scheduleAt(NOW + tPutPeriod_, tPut_);
        }
        else if (msg == discardRate_) {
            add_dl_nongbr_pdr_cell();
            add_ul_nongbr_pdr_cell();
            add_dl_gbr_pdr_cell();
            add_ul_gbr_pdr_cell();

            // add packet discard rate stats for each user
            add_dl_nongbr_pdr_cell_perUser();
            add_ul_nongbr_pdr_cell_perUser();
            add_dl_gbr_pdr_cell_perUser();
            add_ul_gbr_pdr_cell_perUser();

            //reset counters
            packetFlowObserver_->resetDiscardCounter();
            resetDiscardCounterPerUe();
            scheduleAt(NOW + discardRatePeriod_, discardRate_);
        }
        else if (msg == packetDelay_) {
            add_dl_nongbr_delay_perUser();
            add_ul_nongbr_delay_perUser();
            add_dl_gbr_delay_perUser();
            add_ul_gbr_delay_perUser();

            //reset counter
            resetDelayCounterPerUe();
            scheduleAt(NOW + delayPacketPeriod_, packetDelay_);
        }
        else if (msg == pdcpBytes_) {
            add_ul_nongbr_data_volume_ue_perUser();
            add_dl_nongbr_data_volume_ue_perUser();
            add_ul_gbr_data_volume_ue_perUser();
            add_dl_gbr_data_volume_ue_perUser();
            resetBytesCountersPerUe();
            scheduleAt(NOW + dataVolumePeriod_, pdcpBytes_);
        }
        else {
            delete msg;
        }
    }
    else {
        EV << collectorType_ << "::handleMessage - it is not a self message" << endl;
        delete msg;
    }
}

void BaseStationStatsCollector::resetDiscardCounterPerUe()
{
    EV << collectorType_ << "::resetDiscardCounterPerUe " << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        packetFlowObserver_->resetDiscardCounterPerUe(ueId, false);
        packetFlowObserver_->resetDiscardCounterPerUe(ueId, true);
    }
}

void BaseStationStatsCollector::resetDelayCounterPerUe()
{
    EV << collectorType_ << "::resetDelayCounterPerUe " << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        packetFlowObserver_->resetDelayCounterPerUe(ueId, false);
        packetFlowObserver_->resetDelayCounterPerUe(ueId, true);
        ueCollector->resetDelayCounter();
    }
}

void BaseStationStatsCollector::resetThroughputCountersPerUe()
{
    EV << collectorType_ << "::resetThroughputCountersPerUe " << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        packetFlowObserver_->resetThroughputCounterPerUe(ueId, false);
        packetFlowObserver_->resetThroughputCounterPerUe(ueId, true);
    }
}

void BaseStationStatsCollector::resetBytesCountersPerUe()
{
    EV << collectorType_ << "::resetBytesCountersPerUe " << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        packetFlowObserver_->resetDataVolume(ueId, false);
        packetFlowObserver_->resetDataVolume(ueId, true);
    }
}

void BaseStationStatsCollector::pushDrbGbrInfoToUe(MacNodeId ue, UeStatsCollector *ueCollector)
{
    std::map<DrbId, bool> gbrByDrb;
    std::map<DrbId, double> delayBudgetByDrb;
    bool hasGbr = false, hasNonGbr = false;
    const DrbQosEntry *gbrEntry = nullptr, *nonGbrEntry = nullptr;
    const std::map<DrbKey, DrbQosEntry> *qosMap = mac_->getDrbQosMap();
    if (qosMap != nullptr) {
        for (const auto& [key, e] : *qosMap) {
            if (key.getNodeId() != ue)
                continue;
            gbrByDrb[key.getDrbId()] = e.gbr;
            delayBudgetByDrb[key.getDrbId()] = e.delayBudgetMs;
            (e.gbr ? hasGbr : hasNonGbr) = true;
            // representative entry per bucket -- last one found wins if the UE
            // has more than one DRB of the same class (see setDrbQosConfig())
            (e.gbr ? gbrEntry : nonGbrEntry) = &e;
        }
    }
    if (!hasGbr && !hasNonGbr)
        hasNonGbr = true; // no drbQosConfig for this UE -- everything is non-GBR
    ueCollector->setDrbGbrPresence(hasGbr, hasNonGbr);
    ueCollector->setDrbGbrMap(gbrByDrb);
    ueCollector->setDrbDelayBudgetMap(delayBudgetByDrb);
    if (gbrEntry != nullptr)
        ueCollector->setDrbQosConfig(true, gbrEntry->delayBudgetMs, gbrEntry->packetErrorRate, gbrEntry->priorityLevel);
    if (nonGbrEntry != nullptr)
        ueCollector->setDrbQosConfig(false, nonGbrEntry->delayBudgetMs, nonGbrEntry->packetErrorRate, nonGbrEntry->priorityLevel);
}

// BaseStationStatsCollector management methods
void BaseStationStatsCollector::addUeCollector(MacNodeId id, UeStatsCollector *ueCollector)
{
    if (ueCollectors_.find(id) == ueCollectors_.end()) {
        ueCollectors_.insert({id, ueCollector});
        // mac_ is bound at this module's own INITSTAGE_APPLICATION_LAYER; a UE
        // attaching earlier (INITSTAGE_NETWORK_LAYER, the common startup case)
        // gets caught up there instead (see initialize()). A UE attaching later
        // (handover, during real simulation) always finds mac_ already bound.
        if (mac_.getNullable() != nullptr)
            pushDrbGbrInfoToUe(id, ueCollector);
    }
    else {
        throw cRuntimeError("%s::addUeCollector - UeStatsCollector already present for UE node id [%hu]", collectorType_.c_str(), num(id));
    }
}

void BaseStationStatsCollector::removeUeCollector(MacNodeId id)
{
    std::map<MacNodeId, UeStatsCollector *>::iterator it = ueCollectors_.find(id);
    if (it != ueCollectors_.end()) {
        ueCollectors_.erase(it);
        EV << "BaseStationStatsCollector::removeUeCollector - removing UE pfm stats for UE with id[" << id << "]" << endl;
        packetFlowObserver_->deleteUe(id);
    }
    else {
        throw cRuntimeError("%s::removeUeCollector - UeStatsCollector not present for UE node id [%hu]", collectorType_.c_str(), num(id));
    }
}

UeStatsCollector *BaseStationStatsCollector::getUeCollector(MacNodeId id)
{
    std::map<MacNodeId, UeStatsCollector *>::iterator it = ueCollectors_.find(id);
    if (it != ueCollectors_.end()) {
        return it->second;
    }
    else {
        throw cRuntimeError("%s::removeUeCollector - UeStatsCollector not present for UE node id [%hu]", collectorType_.c_str(), num(id));
    }
}

UeStatsCollectorMap *BaseStationStatsCollector::getCollectorMap()
{
    return &ueCollectors_;
}

bool BaseStationStatsCollector::hasUeCollector(MacNodeId id)
{
    return ueCollectors_.find(id) != ueCollectors_.end();
}

void BaseStationStatsCollector::add_dl_total_prb_usage_cell()
{
    double prb_usage = mac_->getUtilization(DL);
    EV << collectorType_ << "::add_dl_total_prb_usage_cell " << prb_usage << "%" << endl;
    dl_total_prb_usage_cell.addValue((int)prb_usage);
}

void BaseStationStatsCollector::add_ul_total_prb_usage_cell()
{
    double prb_usage = mac_->getUtilization(UL);
    EV << collectorType_ << "::add_ul_total_prb_usage_cell " << prb_usage << "%" << endl;
    ul_total_prb_usage_cell.addValue((int)prb_usage);
}

void BaseStationStatsCollector::add_dl_nongbr_prb_usage_cell()
{
    double prb_usage = mac_->getUtilization(DL, false);
    dl_nongbr_prb_usage_cell.addValue((int)prb_usage);
    emit(dlNonGbrPrbUsageCellSignal_, prb_usage);
}

void BaseStationStatsCollector::add_ul_nongbr_prb_usage_cell()
{
    double prb_usage = mac_->getUtilization(UL, false);
    ul_nongbr_prb_usage_cell.addValue((int)prb_usage);
    emit(ulNonGbrPrbUsageCellSignal_, prb_usage);
}

void BaseStationStatsCollector::add_dl_gbr_prb_usage_cell()
{
    double prb_usage = mac_->getUtilization(DL, true);
    dl_gbr_prb_usage_cell.addValue((int)prb_usage);
    emit(dlGbrPrbUsageCellSignal_, prb_usage);
}

void BaseStationStatsCollector::add_ul_gbr_prb_usage_cell()
{
    double prb_usage = mac_->getUtilization(UL, true);
    ul_gbr_prb_usage_cell.addValue((int)prb_usage);
    emit(ulGbrPrbUsageCellSignal_, prb_usage);
}

void BaseStationStatsCollector::add_number_of_active_ue_dl_nongbr_cell()
{
    int users = mac_->getActiveUesNumber(DL, false);
    EV << collectorType_ << "::add_number_of_active_ue_dl_nongbr_cell " << users << endl;
    number_of_active_ue_dl_nongbr_cell.addValue(users);
    emit(numberOfActiveUeDlNonGbrCellSignal_, users);
}

void BaseStationStatsCollector::add_number_of_active_ue_ul_nongbr_cell()
{
    int users = mac_->getActiveUesNumber(UL, false);
    EV << collectorType_ << "::add_number_of_active_ue_ul_nongbr_cell " << users << endl;
    number_of_active_ue_ul_nongbr_cell.addValue(users);
    emit(numberOfActiveUeUlNonGbrCellSignal_, users);
}

void BaseStationStatsCollector::add_number_of_active_ue_dl_gbr_cell()
{
    int users = mac_->getActiveUesNumber(DL, true);
    EV << collectorType_ << "::add_number_of_active_ue_dl_gbr_cell " << users << endl;
    number_of_active_ue_dl_gbr_cell.addValue(users);
    emit(numberOfActiveUeDlGbrCellSignal_, users);
}

void BaseStationStatsCollector::add_number_of_active_ue_ul_gbr_cell()
{
    int users = mac_->getActiveUesNumber(UL, true);
    EV << collectorType_ << "::add_number_of_active_ue_ul_gbr_cell " << users << endl;
    number_of_active_ue_ul_gbr_cell.addValue(users);
    emit(numberOfActiveUeUlGbrCellSignal_, users);
}

// Cell-wide PDR, summed from the per-UE raw counters (not a separate cell-wide
// total): before this fix, DL used packetFlowObserver_->getDiscardedPkt() (the
// eNB's single blended total, mixing every UE/DRB) -- "nongbr" was really "total".
static double pdrFromUeCollectors(const UeStatsCollectorMap& ueCollectors,
        PacketFlowObserverEnb *packetFlowObserver, bool gbr)
{
    DiscardedPkts pair = { 0, 0 };
    for (auto const& [ueId, ueCollector] : ueCollectors) {
        DiscardedPkts temp = packetFlowObserver->getDiscardedPktPerUeRaw(ueId, gbr);
        pair.discarded += temp.discarded;
        pair.total += temp.total;
    }
    return (pair.total == 0) ? 0.0 : ((double)pair.discarded * 1000000) / pair.total;
}

void BaseStationStatsCollector::add_dl_nongbr_pdr_cell()
{
    double discard = pdrFromUeCollectors(ueCollectors_, packetFlowObserver_.get(), false);
    dl_nongbr_pdr_cell.addValue((int)discard);
    emit(dlNonGbrPdrCellSignal_, discard);
}

void BaseStationStatsCollector::add_dl_gbr_pdr_cell()
{
    double discard = pdrFromUeCollectors(ueCollectors_, packetFlowObserver_.get(), true);
    dl_gbr_pdr_cell.addValue((int)discard);
    emit(dlGbrPdrCellSignal_, discard);
}

void BaseStationStatsCollector::add_ul_nongbr_pdr_cell()
{
    double pdr = 0.0;
    DiscardedPkts pair = { 0, 0 };
    DiscardedPkts temp = { 0, 0 };

    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        temp = ueCollector->getULDiscardedPkt(false);
        pair.discarded += temp.discarded;
        pair.total += temp.total;
    }

    if (pair.total == 0)
        pdr = 0.0;
    else
        pdr = ((double)pair.discarded * 1000000) / pair.total;
    ul_nongbr_pdr_cell.addValue((int)pdr);
    emit(ulNonGbrPdrCellSignal_, pdr);
}

void BaseStationStatsCollector::add_ul_gbr_pdr_cell()
{
    double pdr = 0.0;
    DiscardedPkts pair = { 0, 0 };
    DiscardedPkts temp = { 0, 0 };

    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        temp = ueCollector->getULDiscardedPkt(true);
        pair.discarded += temp.discarded;
        pair.total += temp.total;
    }

    if (pair.total == 0)
        pdr = 0.0;
    else
        pdr = ((double)pair.discarded * 1000000) / pair.total;
    ul_gbr_pdr_cell.addValue((int)pdr);
    emit(ulGbrPdrCellSignal_, pdr);
}

//TODO handover management

// for each user save stats

void BaseStationStatsCollector::add_dl_nongbr_pdr_cell_perUser()
{
    EV << collectorType_ << "::add_dl_nongbr_pdr_cell_perUser()" << endl;
    double discard;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        discard = packetFlowObserver_->getDiscardedPktPerUe(ueId, false);
        ueCollector->add_dl_nongbr_pdr_ue((int)discard);
    }
}

void BaseStationStatsCollector::add_dl_gbr_pdr_cell_perUser()
{
    EV << collectorType_ << "::add_dl_gbr_pdr_cell_perUser()" << endl;
    double discard;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        discard = packetFlowObserver_->getDiscardedPktPerUe(ueId, true);
        ueCollector->add_dl_gbr_pdr_ue((int)discard);
    }
}

void BaseStationStatsCollector::add_ul_nongbr_pdr_cell_perUser()
{
    EV << collectorType_ << "::add_ul_nongbr_pdr_cell_perUser()" << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        ueCollector->add_ul_nongbr_pdr_ue();
    }
}

void BaseStationStatsCollector::add_ul_gbr_pdr_cell_perUser()
{
    EV << collectorType_ << "::add_ul_gbr_pdr_cell_perUser()" << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        ueCollector->add_ul_gbr_pdr_ue();
    }
}

void BaseStationStatsCollector::add_ul_nongbr_delay_perUser()
{
    EV << collectorType_ << "::add_ul_nongbr_delay_perUser()" << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        ueCollector->add_ul_nongbr_delay_ue();
    }
}

void BaseStationStatsCollector::add_ul_gbr_delay_perUser()
{
    EV << collectorType_ << "::add_ul_gbr_delay_perUser()" << endl;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        ueCollector->add_ul_gbr_delay_ue();
    }
}

void BaseStationStatsCollector::add_dl_nongbr_delay_perUser()
{
    EV << collectorType_ << "::add_dl_nongbr_delay_perUser()" << endl;
    double delay;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        delay = packetFlowObserver_->getDelayStatsPerUe(ueId, false);
        EV << collectorType_ << "::add_dl_nongbr_delay_perUser - delay: " << delay << " for node id: " << ueId << endl;
        if (delay != 0) {
            ueCollector->add_dl_nongbr_delay_ue((int)delay);
        }
    }
}

void BaseStationStatsCollector::add_dl_gbr_delay_perUser()
{
    EV << collectorType_ << "::add_dl_gbr_delay_perUser()" << endl;
    double delay;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        delay = packetFlowObserver_->getDelayStatsPerUe(ueId, true);
        EV << collectorType_ << "::add_dl_gbr_delay_perUser - delay: " << delay << " for node id: " << ueId << endl;
        if (delay != 0) {
            ueCollector->add_dl_gbr_delay_ue((int)delay);
        }
    }
}

void BaseStationStatsCollector::add_ul_nongbr_data_volume_ue_perUser()
{
    EV << collectorType_ << "::add_ul_nongbr_data_volume_ue_perUser" << endl;
    unsigned int bytes;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        bytes = packetFlowObserver_->getDataVolume(ueId, UL, false);
        EV << collectorType_ << "::add_ul_nongbr_data_volume_ue_perUser - received: " << bytes << "B in UL from node id: " << ueId << endl;
        ueCollector->add_ul_nongbr_data_volume_ue(bytes);
    }
}

void BaseStationStatsCollector::add_ul_gbr_data_volume_ue_perUser()
{
    EV << collectorType_ << "::add_ul_gbr_data_volume_ue_perUser" << endl;
    unsigned int bytes;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        bytes = packetFlowObserver_->getDataVolume(ueId, UL, true);
        EV << collectorType_ << "::add_ul_gbr_data_volume_ue_perUser - received: " << bytes << "B in UL from node id: " << ueId << endl;
        ueCollector->add_ul_gbr_data_volume_ue(bytes);
    }
}

void BaseStationStatsCollector::add_dl_nongbr_data_volume_ue_perUser()
{
    EV << collectorType_ << "::add_dl_nongbr_data_volume_ue_perUser" << endl;
    unsigned int bytes;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        bytes = packetFlowObserver_->getDataVolume(ueId, DL, false);
        EV << collectorType_ << "::add_dl_nongbr_data_volume_ue_perUser - sent: " << bytes << "B in DL to node id: " << ueId << endl;
        ueCollector->add_dl_nongbr_data_volume_ue(bytes);
    }
}

void BaseStationStatsCollector::add_dl_gbr_data_volume_ue_perUser()
{
    EV << collectorType_ << "::add_dl_gbr_data_volume_ue_perUser" << endl;
    unsigned int bytes;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        bytes = packetFlowObserver_->getDataVolume(ueId, DL, true);
        EV << collectorType_ << "::add_dl_gbr_data_volume_ue_perUser - sent: " << bytes << "B in DL to node id: " << ueId << endl;
        ueCollector->add_dl_gbr_data_volume_ue(bytes);
    }
}

void BaseStationStatsCollector::add_dl_nongbr_throughput_ue_perUser()
{
    EV << collectorType_ << "::add_dl_nongbr_throughput_ue_perUser" << endl;
    double throughput;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        throughput = packetFlowObserver_->getThroughputStatsPerUe(ueId, false);
        EV << collectorType_ << "::add_dl_nongbr_throughput_ue_perUser - throughput: " << throughput << " for node " << ueId << endl;
        packetFlowObserver_->resetThroughputCounterPerUe(ueId, false);
        if (throughput > 0.0)
            ueCollector->add_dl_nongbr_throughput_ue((int)throughput);
    }
}

void BaseStationStatsCollector::add_dl_gbr_throughput_ue_perUser()
{
    EV << collectorType_ << "::add_dl_gbr_throughput_ue_perUser" << endl;
    double throughput;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        throughput = packetFlowObserver_->getThroughputStatsPerUe(ueId, true);
        EV << collectorType_ << "::add_dl_gbr_throughput_ue_perUser - throughput: " << throughput << " for node " << ueId << endl;
        packetFlowObserver_->resetThroughputCounterPerUe(ueId, true);
        if (throughput > 0.0)
            ueCollector->add_dl_gbr_throughput_ue((int)throughput);
    }
}

void BaseStationStatsCollector::add_ul_nongbr_throughput_ue_perUser()
{
    EV << collectorType_ << "::add_ul_nongbr_throughput_ue_perUser" << endl;
    double throughput;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        throughput = rlc_->getUeThroughput(ueId, false);
        EV << collectorType_ << "::add_ul_nongbr_throughput_ue_perUser - throughput: " << throughput << " for node " << ueId << endl;
        rlc_->resetThroughputStats(ueId, false);
        if (throughput > 0.0)
            ueCollector->add_ul_nongbr_throughput_ue((int)throughput);
    }
}

void BaseStationStatsCollector::add_ul_gbr_throughput_ue_perUser()
{
    EV << collectorType_ << "::add_ul_gbr_throughput_ue_perUser" << endl;
    double throughput;
    for (auto const& [ueId, ueCollector] : ueCollectors_) {
        throughput = rlc_->getUeThroughput(ueId, true);
        EV << collectorType_ << "::add_ul_gbr_throughput_ue_perUser - throughput: " << throughput << " for node " << ueId << endl;
        rlc_->resetThroughputStats(ueId, true);
        if (throughput > 0.0)
            ueCollector->add_ul_gbr_throughput_ue((int)throughput);
    }
}

/*
 * Getters for RNI service module
 */

int BaseStationStatsCollector::get_ul_nongbr_pdr_cell()
{
    return ul_nongbr_pdr_cell.getMean();
}

int BaseStationStatsCollector::get_dl_nongbr_pdr_cell()
{
    return dl_nongbr_pdr_cell.getMean();
}

int BaseStationStatsCollector::get_ul_gbr_pdr_cell()
{
    return ul_gbr_pdr_cell.getMean();
}

int BaseStationStatsCollector::get_dl_gbr_pdr_cell()
{
    return dl_gbr_pdr_cell.getMean();
}

// Uses getMeanPrecise() (not getMean()) because the mean PRB usage is often
// fractional (e.g. 1.79% with numBands=50) -- truncating to int here would
// silently report 0 for real, non-zero usage.
double BaseStationStatsCollector::get_dl_total_prb_usage_cell() {
    return dl_total_prb_usage_cell.getMeanPrecise();
}

double BaseStationStatsCollector::get_ul_total_prb_usage_cell() {
    return ul_total_prb_usage_cell.getMeanPrecise();
}

int BaseStationStatsCollector::get_dl_nongbr_prb_usage_cell() {
    return dl_nongbr_prb_usage_cell.getMean();
}

int BaseStationStatsCollector::get_ul_nongbr_prb_usage_cell() {
    return ul_nongbr_prb_usage_cell.getMean();
}

int BaseStationStatsCollector::get_dl_gbr_prb_usage_cell() {
    return dl_gbr_prb_usage_cell.getMean();
}

int BaseStationStatsCollector::get_ul_gbr_prb_usage_cell() {
    return ul_gbr_prb_usage_cell.getMean();
}

int BaseStationStatsCollector::get_number_of_active_ue_dl_nongbr_cell() {
    return number_of_active_ue_dl_nongbr_cell.getMean();
}

int BaseStationStatsCollector::get_number_of_active_ue_ul_nongbr_cell() {
    return number_of_active_ue_ul_nongbr_cell.getMean();
}

int BaseStationStatsCollector::get_number_of_active_ue_dl_gbr_cell() {
    return number_of_active_ue_dl_gbr_cell.getMean();
}

int BaseStationStatsCollector::get_number_of_active_ue_ul_gbr_cell() {
    return number_of_active_ue_ul_gbr_cell.getMean();
}

const mec::Ecgi& BaseStationStatsCollector::getEcgi() const
{
    return ecgi_;
}

MacCellId BaseStationStatsCollector::getCellId() const
{
    return cellInfo_->getMacCellId();
}

void BaseStationStatsCollector::resetStats(MacNodeId nodeId)
{
    auto ue = ueCollectors_.find(nodeId);
    if (ue != ueCollectors_.end())
        ue->second->resetStats();
}

} //namespace

