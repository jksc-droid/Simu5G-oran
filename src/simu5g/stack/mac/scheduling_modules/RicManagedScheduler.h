//
//                  Simu5G
//
// RicManagedScheduler: a separate, RIC CONTROL-aware scheduler discipline.
// Deliberately NOT a modification of QoSAwareScheduler (project requirement
// -- see doc/fixes) so that the already-validated QOS_PF discipline stays
// byte-for-byte unchanged. Extends it by inheritance to reuse its QoS-weight/
// proportional-fair machinery (computeQosWeight(), getDrbQosForCid(),
// commitSchedule(), all protected members), and overrides prepareSchedule()
// to enforce RRM policies (see RrmPolicy.h) on top of QoSAwareScheduler's own
// proportional-fair quota computation, per CID (= per DRB): a guarantee pass
// serves min/dedicated shares first, unused dedicated shares are kept out of
// the proportional pass, and max caps each policy's total. A policy is per-DRB if one
// was set for that (UE, DRB) (setRrmPolicy(ue, drb, ...)), else the UE-wide
// one applies to each of that UE's DRBs (set via E2AgentApp::onControlRequest,
// which only carries a UE id). A UE-wide policy's shares are shared by all
// of that UE's DRBs (accounting is per policy, not per CID).
//
// Because QoSAwareScheduler::prepareSchedule() has no extension point
// (its intermediate state -- per-CID scores, per-node quotas -- is all
// local variables, not members or virtual steps), and it must not be
// touched to add one, this method's body is a copy of
// QoSAwareScheduler::prepareSchedule() with the policy steps added. Keep the two in sync manually if
// QoSAwareScheduler::prepareSchedule() changes.
//

#ifndef STACK_MAC_SCHEDULING_MODULES_RICMANAGEDSCHEDULER_H_
#define STACK_MAC_SCHEDULING_MODULES_RICMANAGEDSCHEDULER_H_

#include "simu5g/stack/mac/scheduling_modules/QoSAwareScheduler.h"
#include "simu5g/stack/mac/RrmPolicy.h"

namespace simu5g {

class RicManagedScheduler : public QoSAwareScheduler
{
  protected:
    const std::map<MacNodeId, RrmPolicy> *rrmPolicyMap_ = nullptr;
    const std::map<DrbKey, RrmPolicy> *rrmDrbPolicyMap_ = nullptr;
    std::map<DrbKey, RrmSchedStats> *rrmSchedStats_ = nullptr;

    // ricSharingMode = "PF": share the TTI as LtePf does instead of by quotas
    bool pfMode_ = false;
    void preparePfSchedule();

    // Policy for a CID: the per-DRB entry if any, else the UE-wide one, else nullptr.
    const RrmPolicy *findPolicy(MacCid cid);

  public:
    RicManagedScheduler(Binder* binder, double pfAlpha) : QoSAwareScheduler(binder, pfAlpha) {}
    void setRrmPolicyMap(const std::map<MacNodeId, RrmPolicy> *m) { rrmPolicyMap_ = m; }
    void setRrmDrbPolicyMap(const std::map<DrbKey, RrmPolicy> *m) { rrmDrbPolicyMap_ = m; }
    void setRrmSchedStats(std::map<DrbKey, RrmSchedStats> *s) { rrmSchedStats_ = s; }
    void setPfMode(bool pf) { pfMode_ = pf; }
    void prepareSchedule() override;
    void commitSchedule() override;
};

} // namespace simu5g

#endif /* STACK_MAC_SCHEDULING_MODULES_RICMANAGEDSCHEDULER_H_ */
