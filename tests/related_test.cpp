// Host test: related content of a game (update + DLCs to offer, dialog options, queue order).
// Build/run: tests/run_tests.sh
#include "../src/related.hpp"

#include <stdio.h>
#include <string>
#include <vector>

static int s_failed = 0;
#define CHECK(cond)                                                       \
    do                                                                    \
    {                                                                     \
        if (!(cond))                                                      \
        {                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            s_failed++;                                                   \
        }                                                                 \
    } while (0)

static RelatedUpdate Upd(int index, const char *version, UpdateVerdict v, bool queued = false, double fw = 0.0)
{
    RelatedUpdate u;
    u.index = index;
    u.version = version;
    u.size = 1000 + index;
    u.eval.verdict = v;
    u.eval.requiredFw = fw;
    u.queued = queued;
    return u;
}

static RelatedDlc Dlc(int index, const char *key, bool installed = false, bool queued = false, double fw = 0.0)
{
    RelatedDlc d;
    d.index = index;
    d.key = key;
    d.size = 10 * index;
    d.installed = installed;
    d.queued = queued;
    d.requiredFw = fw;
    return d;
}

static bool Same(const std::vector<int> &a, const std::vector<int> &b) { return a == b; }

int main()
{
    // Update + DLCs, one DLC installed, one queued, one listed twice, one for a newer FW.
    {
        std::vector<RelatedUpdate> u = {Upd(10, "01.05", UPD_NOT_NEEDED), Upd(11, "01.18", UPD_NEEDED), Upd(12, "01.30", UPD_NOT_FOR_FW, false, 9.5)};
        std::vector<RelatedDlc> d = {Dlc(20, "A"), Dlc(21, "B", true), Dlc(22, "C", false, true), Dlc(23, "A"), Dlc(24, "D", false, false, 11.0),
                                     Dlc(25, "E")};
        RelatedPlan p = PlanRelated(u, d, 9.0);
        CHECK(p.update == 11 && p.updateVersion == "01.18" && p.updateBytes == 1011 && !p.updateRecommended);
        CHECK(p.updates == 3 && !p.upToDate && !p.updateQueued);
        CHECK(p.dlcTotal == 5 && p.dlcInstalled == 1 && p.dlcQueued == 1 && p.dlcBlocked == 1);
        CHECK(Same(p.dlcs, {20, 25}) && p.dlcBytes == 450 && p.dlcSizes.size() == 2);
        CHECK(p.Any() && p.Shown());
        std::vector<RelatedOption> o = RelatedOptions(p);
        CHECK(o.size() == 4 && o[0] == REL_ALL && o[1] == REL_GAME_UPDATE && o[2] == REL_CHOOSE && o[3] == REL_ONLY_GAME);
        CHECK(Same(RelatedQueueFor(REL_ALL, 1, p), {1, 11, 20, 25}));
        CHECK(Same(RelatedQueueFor(REL_GAME_UPDATE, 1, p), {1, 11}));
        CHECK(Same(RelatedQueueFor(REL_ONLY_GAME, 1, p), {1}));
        CHECK(Same(RelatedQueuePicked(1, p, {false, true, true}), {1, 20, 25}));
        CHECK(Same(RelatedQueuePicked(1, p, {true, false, true}), {1, 11, 25}));
        CHECK(Same(RelatedQueuePicked(-1, p, {true, true, false}), {11, 20})); // details page: no game
        // FW unknown: the DLC for 11.00 is offered too.
        RelatedPlan q = PlanRelated(u, d, 0.0);
        CHECK(Same(q.dlcs, {20, 24, 25}) && q.dlcBlocked == 0);
    }
    // A DLC listed twice: installed under the second entry -> installed; queued under one -> not offered.
    {
        std::vector<RelatedDlc> d = {Dlc(1, "X"), Dlc(2, "X", true), Dlc(3, "Y"), Dlc(4, "Y", false, true)};
        RelatedPlan p = PlanRelated({}, d, 9.0);
        CHECK(p.dlcTotal == 2 && p.dlcInstalled == 1 && p.dlcQueued == 1 && p.dlcs.empty() && !p.Any() && p.Shown());
        CHECK(RelatedOptions(p).empty());
    }
    // A DLC listed twice, first entry for a newer FW: the second one is offered.
    {
        std::vector<RelatedDlc> d = {Dlc(1, "X", false, false, 11.0), Dlc(2, "X")};
        RelatedPlan p = PlanRelated({}, d, 9.0);
        CHECK(Same(p.dlcs, {2}) && p.dlcBlocked == 0);
        std::vector<RelatedOption> o = RelatedOptions(p);
        CHECK(o.size() == 2 && o[0] == REL_GAME_DLC && o[1] == REL_ONLY_GAME);
    }
    // Only DLCs (several): Game + all DLC, Choose, Only the game.
    {
        RelatedPlan p = PlanRelated({}, {Dlc(1, "X"), Dlc(2, "Y")}, 9.0);
        std::vector<RelatedOption> o = RelatedOptions(p);
        CHECK(o.size() == 3 && o[0] == REL_GAME_DLC && o[1] == REL_CHOOSE && o[2] == REL_ONLY_GAME);
        CHECK(Same(RelatedQueueFor(REL_GAME_DLC, 0, p), {0, 1, 2}));
    }
    // Only an update: Game + update, Only the game.
    {
        RelatedPlan p = PlanRelated({Upd(5, "01.01", UPD_RECOMMENDED)}, {}, 9.0);
        CHECK(p.update == 5 && p.updateRecommended);
        std::vector<RelatedOption> o = RelatedOptions(p);
        CHECK(o.size() == 2 && o[0] == REL_GAME_UPDATE && o[1] == REL_ONLY_GAME);
    }
    // Needed beats a newer Recommended; the newest of two Needed wins.
    {
        RelatedPlan p = PlanRelated({Upd(5, "01.20", UPD_RECOMMENDED), Upd(6, "01.10", UPD_NEEDED)}, {}, 9.0);
        CHECK(p.update == 6);
        p = PlanRelated({Upd(5, "01.10", UPD_NEEDED), Upd(6, "01.20", UPD_NEEDED)}, {}, 9.0);
        CHECK(p.update == 6);
    }
    // The installable update already queued: not offered again, reported.
    {
        RelatedPlan p = PlanRelated({Upd(5, "01.18", UPD_NEEDED, true)}, {}, 9.0);
        CHECK(p.update < 0 && p.updateQueued && p.updateVersion == "01.18" && !p.Any());
    }
    // Up to date; only updates for a newer FW; nothing in the list.
    {
        RelatedPlan p = PlanRelated({Upd(5, "10.05", UPD_INSTALLED), Upd(6, "01.00", UPD_NOT_NEEDED)}, {}, 9.0);
        CHECK(p.upToDate && p.update < 0 && p.Shown() && !p.Any());
        p = PlanRelated({Upd(5, "01.30", UPD_NOT_FOR_FW, false, 9.5), Upd(6, "01.20", UPD_NOT_FOR_FW, false, 9.5)}, {}, 9.0);
        CHECK(!p.upToDate && p.blockedVersion == "01.30" && p.blockedFw == 9.5 && !p.Any());
        p = PlanRelated({}, {}, 9.0);
        CHECK(!p.Shown() && !p.Any() && RelatedOptions(p).empty());
    }
    // Queue order never repeats an index.
    CHECK(Same(RelatedQueue(3, 3, {4, 4, 5}), {3, 4, 5}));
    CHECK(Same(RelatedQueue(-1, -1, {}), {}));

    if (s_failed)
    {
        printf("related_test: %d failed\n", s_failed);
        return 1;
    }
    printf("related_test: ok\n");
    return 0;
}
