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

#include <inet/common/ModuleAccess.h>
#include <inet/networklayer/common/NetworkInterface.h>

#include "simu5g/corenetwork/statsCollector/UeStatsCollector.h"
#include "simu5g/stack/mac/LteMacBase.h"
#include "simu5g/stack/packetFlowObserver/PacketFlowObserverUe.h"

namespace simu5g {

Define_Module(UeStatsCollector);

simsignal_t UeStatsCollector::dlNonGbrDelayUeSignal_ = cComponent::registerSignal("dlNonGbrDelayUe");
simsignal_t UeStatsCollector::dlGbrDelayUeSignal_ = cComponent::registerSignal("dlGbrDelayUe");
simsignal_t UeStatsCollector::ulNonGbrDelayUeSignal_ = cComponent::registerSignal("ulNonGbrDelayUe");
simsignal_t UeStatsCollector::ulGbrDelayUeSignal_ = cComponent::registerSignal("ulGbrDelayUe");
simsignal_t UeStatsCollector::dlNonGbrPdrUeSignal_ = cComponent::registerSignal("dlNonGbrPdrUe");
simsignal_t UeStatsCollector::dlGbrPdrUeSignal_ = cComponent::registerSignal("dlGbrPdrUe");
simsignal_t UeStatsCollector::ulNonGbrPdrUeSignal_ = cComponent::registerSignal("ulNonGbrPdrUe");
simsignal_t UeStatsCollector::ulGbrPdrUeSignal_ = cComponent::registerSignal("ulGbrPdrUe");
simsignal_t UeStatsCollector::dlNonGbrThroughputUeSignal_ = cComponent::registerSignal("dlNonGbrThroughputUe");
simsignal_t UeStatsCollector::dlGbrThroughputUeSignal_ = cComponent::registerSignal("dlGbrThroughputUe");
simsignal_t UeStatsCollector::ulNonGbrThroughputUeSignal_ = cComponent::registerSignal("ulNonGbrThroughputUe");
simsignal_t UeStatsCollector::ulGbrThroughputUeSignal_ = cComponent::registerSignal("ulGbrThroughputUe");
simsignal_t UeStatsCollector::dlNonGbrDataVolumeUeSignal_ = cComponent::registerSignal("dlNonGbrDataVolumeUe");
simsignal_t UeStatsCollector::dlGbrDataVolumeUeSignal_ = cComponent::registerSignal("dlGbrDataVolumeUe");
simsignal_t UeStatsCollector::ulNonGbrDataVolumeUeSignal_ = cComponent::registerSignal("ulNonGbrDataVolumeUe");
simsignal_t UeStatsCollector::ulGbrDataVolumeUeSignal_ = cComponent::registerSignal("ulGbrDataVolumeUe");
simsignal_t UeStatsCollector::nonGbrDelayBudgetSignal_ = cComponent::registerSignal("nonGbrDelayBudget");
simsignal_t UeStatsCollector::gbrDelayBudgetSignal_ = cComponent::registerSignal("gbrDelayBudget");
simsignal_t UeStatsCollector::nonGbrPacketErrorRateSignal_ = cComponent::registerSignal("nonGbrPacketErrorRate");
simsignal_t UeStatsCollector::gbrPacketErrorRateSignal_ = cComponent::registerSignal("gbrPacketErrorRate");
simsignal_t UeStatsCollector::nonGbrPriorityLevelSignal_ = cComponent::registerSignal("nonGbrPriorityLevel");
simsignal_t UeStatsCollector::gbrPriorityLevelSignal_ = cComponent::registerSignal("gbrPriorityLevel");

void UeStatsCollector::initialize(int stage)
{
    if (stage == inet::INITSTAGE_LOCAL) {
        collectorType_ = par("collectorType").stringValue();
    }
    else if (stage == inet::INITSTAGE_APPLICATION_LAYER) { // same as lteMacUe, when reading the interface entry
        Binder *binder = inet::getModuleFromPar<Binder>(par("binderModule"), this);

        mac_.reference(this, "macModule", true);
        associateId_.value = binder->getIPv4Address(mac_->getMacNodeId()).str(); // UE_IPV4_ADDRESS
        associateId_.type = "1"; // UE_IPV4_ADDRESS

        /*
         * Get packetFlowObserver if present.
         * When the UE has both Lte and NR NIC, two UeStatsCollector are created.
         * So each of them has to get the correct reference of the packetFlowObserver,
         * since they are split, too.
         */

        bool isNr_ = (std::string(getContainingNicModule(mac_)->getComponentType()->getName()) == "NrNicUe");

        packetFlowObserver_.reference(this, "packetFlowObserverModule", isNr_);

        // packet delay
        ul_nongbr_delay_ue.init("ul_nongbr_delay_ue", par("delayPacketPeriods"), par("movingAverage"));
        dl_nongbr_delay_ue.init("dl_nongbr_delay_ue", par("delayPacketPeriods"), par("movingAverage"));
        // packet discard rate
        ul_nongbr_pdr_ue.init("ul_nongbr_pdr_ue", par("discardRatePeriods"), par("movingAverage"));
        dl_nongbr_pdr_ue.init("dl_nongbr_pdr_ue", par("discardRatePeriods"), par("movingAverage"));
        // scheduled throughput
        ul_nongbr_throughput_ue.init("ul_nongbr_throughput_ue", par("tPutPeriods"), par("movingAverage"));
        dl_nongbr_throughput_ue.init("dl_nongbr_throughput_ue", par("tPutPeriods"), par("movingAverage"));
        // data volume
        ul_nongbr_data_volume_ue.init("ul_nongbr_data_volume_ue", par("dataVolumePeriods"), par("movingAverage"));
        dl_nongbr_data_volume_ue.init("dl_nongbr_data_volume_ue", par("dataVolumePeriods"), par("movingAverage"));

        // GBR counterparts (see hasGbrDrb_/setDrbGbrPresence)
        ul_gbr_delay_ue.init("ul_gbr_delay_ue", par("delayPacketPeriods"), par("movingAverage"));
        dl_gbr_delay_ue.init("dl_gbr_delay_ue", par("delayPacketPeriods"), par("movingAverage"));
        ul_gbr_pdr_ue.init("ul_gbr_pdr_ue", par("discardRatePeriods"), par("movingAverage"));
        dl_gbr_pdr_ue.init("dl_gbr_pdr_ue", par("discardRatePeriods"), par("movingAverage"));
        ul_gbr_throughput_ue.init("ul_gbr_throughput_ue", par("tPutPeriods"), par("movingAverage"));
        dl_gbr_throughput_ue.init("dl_gbr_throughput_ue", par("tPutPeriods"), par("movingAverage"));
        ul_gbr_data_volume_ue.init("ul_gbr_data_volume_ue", par("dataVolumePeriods"), par("movingAverage"));
        dl_gbr_data_volume_ue.init("dl_gbr_data_volume_ue", par("dataVolumePeriods"), par("movingAverage"));
    }
}

void UeStatsCollector::resetDelayCounter()
{
    if (packetFlowObserver_ != nullptr) {
        packetFlowObserver_->resetDelayCounter(false);
        packetFlowObserver_->resetDelayCounter(true);
    }
}

void UeStatsCollector::add_ul_nongbr_delay_ue()
{
    if (packetFlowObserver_ != nullptr) {
        double delay = packetFlowObserver_->getDelayStats(false);
        if (delay != 0)
            EV << "UeStatsCollector::add_ul_nongbr_delay_ue() - delay: " << delay << endl;
        ul_nongbr_delay_ue.addValue((int)delay);
        emit(ulNonGbrDelayUeSignal_, delay);
    }
}

void UeStatsCollector::add_ul_gbr_delay_ue()
{
    if (packetFlowObserver_ != nullptr) {
        double delay = packetFlowObserver_->getDelayStats(true);
        if (delay != 0)
            EV << "UeStatsCollector::add_ul_gbr_delay_ue() - delay: " << delay << endl;
        ul_gbr_delay_ue.addValue((int)delay);
        emit(ulGbrDelayUeSignal_, delay);
    }
}

// called by the eNodeBCollector
void UeStatsCollector::add_dl_nongbr_delay_ue(double value)
{
    dl_nongbr_delay_ue.addValue(value);
    emit(dlNonGbrDelayUeSignal_, value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_dl_gbr_delay_ue(double value)
{
    dl_gbr_delay_ue.addValue(value);
    emit(dlGbrDelayUeSignal_, value);
}

void UeStatsCollector::add_ul_nongbr_pdr_ue()
{
    DiscardedPkts pair = packetFlowObserver_->getDiscardedPkt(false);
    double rate = (pair.total == 0) ? 0.0 : ((double)pair.discarded * 1000000) / pair.total;
    ul_nongbr_pdr_ue.addValue((int)rate);
    emit(ulNonGbrPdrUeSignal_, rate);
}

void UeStatsCollector::add_ul_gbr_pdr_ue()
{
    DiscardedPkts pair = packetFlowObserver_->getDiscardedPkt(true);
    double rate = (pair.total == 0) ? 0.0 : ((double)pair.discarded * 1000000) / pair.total;
    ul_gbr_pdr_ue.addValue((int)rate);
    emit(ulGbrPdrUeSignal_, rate);
}

// called by the eNodeBCollector
void UeStatsCollector::add_dl_nongbr_pdr_ue(double value)
{
    dl_nongbr_pdr_ue.addValue(value);
    emit(dlNonGbrPdrUeSignal_, value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_dl_gbr_pdr_ue(double value)
{
    dl_gbr_pdr_ue.addValue(value);
    emit(dlGbrPdrUeSignal_, value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_ul_nongbr_throughput_ue(double value)
{
    ul_nongbr_throughput_ue.addValue(value);
    emit(ulNonGbrThroughputUeSignal_, value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_ul_gbr_throughput_ue(double value)
{
    ul_gbr_throughput_ue.addValue(value);
    emit(ulGbrThroughputUeSignal_, value);
}

void UeStatsCollector::add_dl_nongbr_throughput_ue(double value)
{
    dl_nongbr_throughput_ue.addValue(value);
    emit(dlNonGbrThroughputUeSignal_, value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_dl_gbr_throughput_ue(double value)
{
    dl_gbr_throughput_ue.addValue(value);
    emit(dlGbrThroughputUeSignal_, value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_ul_nongbr_data_volume_ue(unsigned int value)
{
    ul_nongbr_data_volume_ue.addValue(value);
    emit(ulNonGbrDataVolumeUeSignal_, (unsigned long)value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_ul_gbr_data_volume_ue(unsigned int value)
{
    ul_gbr_data_volume_ue.addValue(value);
    emit(ulGbrDataVolumeUeSignal_, (unsigned long)value);
}

void UeStatsCollector::add_dl_nongbr_data_volume_ue(unsigned int value)
{
    dl_nongbr_data_volume_ue.addValue(value);
    emit(dlNonGbrDataVolumeUeSignal_, (unsigned long)value);
}

// called by the eNodeBCollector
void UeStatsCollector::add_dl_gbr_data_volume_ue(unsigned int value)
{
    dl_gbr_data_volume_ue.addValue(value);
    emit(dlGbrDataVolumeUeSignal_, (unsigned long)value);
}

int UeStatsCollector::get_ul_nongbr_delay_ue()
{
    return hasNonGbrDrb_ ? ul_nongbr_delay_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_nongbr_delay_ue()
{
    return hasNonGbrDrb_ ? dl_nongbr_delay_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_gbr_delay_ue()
{
    return hasGbrDrb_ ? dl_gbr_delay_ue.getMean() : -1;
}

int UeStatsCollector::get_ul_gbr_delay_ue()
{
    return hasGbrDrb_ ? ul_gbr_delay_ue.getMean() : -1;
}

int UeStatsCollector::get_ul_nongbr_pdr_ue()
{
    return hasNonGbrDrb_ ? ul_nongbr_pdr_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_nongbr_pdr_ue()
{
    return hasNonGbrDrb_ ? dl_nongbr_pdr_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_gbr_pdr_ue()
{
    return hasGbrDrb_ ? dl_gbr_pdr_ue.getMean() : -1;
}

int UeStatsCollector::get_ul_gbr_pdr_ue()
{
    return hasGbrDrb_ ? ul_gbr_pdr_ue.getMean() : -1;
}

int UeStatsCollector::get_ul_nongbr_throughput_ue()
{
    return hasNonGbrDrb_ ? ul_nongbr_throughput_ue.getMean() : -1;
}

int UeStatsCollector::get_ul_gbr_throughput_ue()
{
    return hasGbrDrb_ ? ul_gbr_throughput_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_nongbr_throughput_ue()
{
    return hasNonGbrDrb_ ? dl_nongbr_throughput_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_gbr_throughput_ue()
{
    return hasGbrDrb_ ? dl_gbr_throughput_ue.getMean() : -1;
}

int UeStatsCollector::get_ul_nongbr_data_volume_ue()
{
    return hasNonGbrDrb_ ? ul_nongbr_data_volume_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_nongbr_data_volume_ue()
{
    return hasNonGbrDrb_ ? dl_nongbr_data_volume_ue.getMean() : -1;
}

int UeStatsCollector::get_dl_gbr_data_volume_ue()
{
    return hasGbrDrb_ ? dl_gbr_data_volume_ue.getMean() : -1;
}

int UeStatsCollector::get_ul_gbr_data_volume_ue()
{
    return hasGbrDrb_ ? ul_gbr_data_volume_ue.getMean() : -1;
}

void UeStatsCollector::setDrbQosConfig(bool gbr, double delayBudgetMs, double packetErrorRate, int priorityLevel)
{
    if (gbr) {
        emit(gbrDelayBudgetSignal_, delayBudgetMs);
        emit(gbrPacketErrorRateSignal_, packetErrorRate);
        emit(gbrPriorityLevelSignal_, priorityLevel);
    }
    else {
        emit(nonGbrDelayBudgetSignal_, delayBudgetMs);
        emit(nonGbrPacketErrorRateSignal_, packetErrorRate);
        emit(nonGbrPriorityLevelSignal_, priorityLevel);
    }
}

DiscardedPkts UeStatsCollector::getULDiscardedPkt(bool gbr)
{
    DiscardedPkts pair = { 0, 0 };
    if (packetFlowObserver_ != nullptr) {
        pair = packetFlowObserver_->getDiscardedPkt(gbr);
    }
    return pair;
}

void UeStatsCollector::resetStats()
{
    packetFlowObserver_->clearStats();
    // packet delay
    ul_nongbr_delay_ue.reset();
    dl_nongbr_delay_ue.reset();
    // packet discard rate
    ul_nongbr_pdr_ue.reset();
    dl_nongbr_pdr_ue.reset();
    // scheduled throughput
    ul_nongbr_throughput_ue.reset();
    dl_nongbr_throughput_ue.reset();
    // data volume
    ul_nongbr_data_volume_ue.reset();
    dl_nongbr_data_volume_ue.reset();
    // GBR counterparts
    ul_gbr_delay_ue.reset();
    dl_gbr_delay_ue.reset();
    ul_gbr_pdr_ue.reset();
    dl_gbr_pdr_ue.reset();
    ul_gbr_throughput_ue.reset();
    dl_gbr_throughput_ue.reset();
    ul_gbr_data_volume_ue.reset();
    dl_gbr_data_volume_ue.reset();
}

} //namespace
