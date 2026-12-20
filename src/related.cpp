#include "related.hpp"

#include <algorithm>
#include <map>

RelatedPlan PlanRelated(const std::vector<RelatedUpdate> &updates, const std::vector<RelatedDlc> &dlcs, double consoleFw)
{
    RelatedPlan plan;
    plan.updates = (int)updates.size();

    // Updates are cumulative: one to offer, Needed before Recommended, then the newest.
    const RelatedUpdate *best = nullptr, *blocked = nullptr;
    bool installed = false;
    for (const RelatedUpdate &u : updates)
    {
        if (IsInstallable(u.eval.verdict))
        {
            if (!best || (u.eval.verdict == UPD_NEEDED && best->eval.verdict != UPD_NEEDED) ||
                (u.eval.verdict == best->eval.verdict && VersionKey(u.version) > VersionKey(best->version)))
                best = &u;
        }
        else if (u.eval.verdict == UPD_INSTALLED)
            installed = true;
        else if (u.eval.verdict == UPD_NOT_FOR_FW && (!blocked || VersionKey(u.version) > VersionKey(blocked->version)))
            blocked = &u;
    }
    if (best)
    {
        bool anyQueued = false;
        for (const RelatedUpdate &u : updates)
            anyQueued |= IsInstallable(u.eval.verdict) && u.queued;
        if (anyQueued)
        {
            plan.updateQueued = true;
            plan.updateVersion = best->version;
        }
        else
        {
            plan.update = best->index;
            plan.updateVersion = best->version;
            plan.updateBytes = best->size;
            plan.updateRecommended = best->eval.verdict == UPD_RECOMMENDED;
        }
    }
    else
    {
        plan.upToDate = installed;
        if (blocked)
        {
            plan.blockedVersion = blocked->version;
            plan.blockedFw = blocked->eval.requiredFw;
        }
    }

    // DLCs: one per key; installed, else queued, else installable under any of its entries wins.
    enum { BLOCKED, OFFER, QUEUED, INSTALLED };
    std::map<std::string, int> state;
    std::vector<std::string> order;
    for (const RelatedDlc &d : dlcs)
    {
        int s = d.installed ? INSTALLED : d.queued ? QUEUED : (consoleFw > 0.0 && d.requiredFw > consoleFw + 0.001) ? BLOCKED : OFFER;
        auto found = state.find(d.key);
        if (found == state.end())
        {
            state[d.key] = s;
            order.push_back(d.key);
        }
        else if (s > found->second)
            found->second = s;
    }
    plan.dlcTotal = (int)order.size();
    for (const std::string &key : order)
    {
        int s = state[key];
        plan.dlcInstalled += s == INSTALLED;
        plan.dlcQueued += s == QUEUED;
        plan.dlcBlocked += s == BLOCKED;
        if (s != OFFER)
            continue;
        for (const RelatedDlc &d : dlcs) // the first entry of that DLC that fits the FW
            if (d.key == key && !(consoleFw > 0.0 && d.requiredFw > consoleFw + 0.001))
            {
                plan.dlcs.push_back(d.index);
                plan.dlcSizes.push_back(d.size);
                plan.dlcBytes += d.size;
                break;
            }
    }
    return plan;
}

std::vector<RelatedOption> RelatedOptions(const RelatedPlan &plan)
{
    std::vector<RelatedOption> out;
    bool upd = plan.update >= 0, dlc = !plan.dlcs.empty();
    if (upd && dlc)
        out = {REL_ALL, REL_GAME_UPDATE, REL_CHOOSE, REL_ONLY_GAME};
    else if (upd)
        out = {REL_GAME_UPDATE, REL_ONLY_GAME};
    else if (dlc && plan.dlcs.size() > 1)
        out = {REL_GAME_DLC, REL_CHOOSE, REL_ONLY_GAME};
    else if (dlc)
        out = {REL_GAME_DLC, REL_ONLY_GAME};
    return out;
}

std::vector<int> RelatedQueue(int game, int update, const std::vector<int> &dlcs)
{
    std::vector<int> out;
    auto add = [&](int idx) {
        if (idx >= 0 && std::find(out.begin(), out.end(), idx) == out.end())
            out.push_back(idx);
    };
    add(game);
    add(update);
    for (int d : dlcs)
        add(d);
    return out;
}

std::vector<int> RelatedQueueFor(RelatedOption option, int game, const RelatedPlan &plan)
{
    static const std::vector<int> none;
    switch (option)
    {
    case REL_ALL: return RelatedQueue(game, plan.update, plan.dlcs);
    case REL_GAME_UPDATE: return RelatedQueue(game, plan.update, none);
    case REL_GAME_DLC: return RelatedQueue(game, -1, plan.dlcs);
    default: return RelatedQueue(game, -1, none); // Choose... goes through RelatedQueuePicked
    }
}

std::vector<int> RelatedQueuePicked(int game, const RelatedPlan &plan, const std::vector<bool> &picks)
{
    size_t k = 0;
    int update = -1;
    if (plan.update >= 0)
    {
        if (k < picks.size() && picks[k])
            update = plan.update;
        k++;
    }
    std::vector<int> dlcs;
    for (size_t i = 0; i < plan.dlcs.size(); i++, k++)
        if (k < picks.size() && picks[k])
            dlcs.push_back(plan.dlcs[i]);
    return RelatedQueue(game, update, dlcs);
}
