#pragma once

// Related content of a game (its update and DLCs in the catalog): what to offer when the game is queued
// and what the details page shows. Pure (no console APIs, no catalog): builds on the host for
// tests/related_test.

#include <stdint.h>
#include <string>
#include <vector>

#include "updates_eval.hpp"

struct RelatedUpdate
{
    int index = -1;       // catalog index
    std::string version;  // "01.18"
    uint64_t size = 0;
    UpdateEval eval;      // from EvaluateUpdates over all the title's updates
    bool queued = false;  // in the download queue (or running)
};

struct RelatedDlc
{
    int index = -1;       // catalog index
    std::string key;      // content id, or the URL when unknown (the same DLC listed twice counts once)
    uint64_t size = 0;
    double requiredFw = 0.0;
    bool installed = false;
    bool queued = false;
};

struct RelatedPlan
{
    int update = -1;             // catalog index of the update to offer (the evaluation's Needed/Recommended), -1 none
    std::string updateVersion;
    uint64_t updateBytes = 0;
    bool updateRecommended = false; // Recommended rather than Needed
    bool updateQueued = false;      // the installable update is already in the queue
    bool upToDate = false;          // nothing installable and an update of the list is installed
    std::string blockedVersion;     // nothing installable: newest update that needs a newer FW
    double blockedFw = 0.0;
    int updates = 0;                // updates of the title in the list

    std::vector<int> dlcs;       // DLCs to offer (not installed, not queued, fit the FW), list order
    std::vector<uint64_t> dlcSizes; // parallel to dlcs
    uint64_t dlcBytes = 0;
    int dlcTotal = 0, dlcInstalled = 0, dlcQueued = 0, dlcBlocked = 0; // distinct DLCs

    bool Any() const { return update >= 0 || !dlcs.empty(); } // something to queue
    bool Shown() const { return updates > 0 || dlcTotal > 0; } // the details page has a block
};

// consoleFw <= 0: unknown, DLC firmware not checked (the update evaluation did its own check).
RelatedPlan PlanRelated(const std::vector<RelatedUpdate> &updates, const std::vector<RelatedDlc> &dlcs, double consoleFw);

enum RelatedOption
{
    REL_ALL,         // game + update + all DLCs
    REL_GAME_UPDATE, // game + update
    REL_GAME_DLC,    // game + all DLCs (no update to offer)
    REL_CHOOSE,      // checklist of the update and each DLC
    REL_ONLY_GAME
};

// The dialog's options in order; empty when there is nothing related (no dialog).
std::vector<RelatedOption> RelatedOptions(const RelatedPlan &plan);

// Queue order: the game (if >= 0), the update (if >= 0), then the DLCs; no index twice.
std::vector<int> RelatedQueue(int game, int update, const std::vector<int> &dlcs);
std::vector<int> RelatedQueueFor(RelatedOption option, int game, const RelatedPlan &plan);
// Choose...: picks[0] is the update when the plan has one, then one per plan.dlcs.
std::vector<int> RelatedQueuePicked(int game, const RelatedPlan &plan, const std::vector<bool> &picks);
