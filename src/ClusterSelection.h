#pragma once

#include "Interaction.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace history {

// Keep only cluster identities and labels. The underlying data and the
// potentially very large point selections never enter the history.
struct ClusterSelection {
    NamedIds names;

    // Select-all can span hundreds of thousands of clusters. Avoid building
    // a map and a history row of that size on each mouse move.
    static constexpr std::size_t maximumNamedClusters = 100;

    // The dataset reports the count separately. Keep the labels only when
    // the complete selection can be identified within the display limit.
    static ClusterSelection snapshot(const auto& clusters, const std::vector<std::uint32_t>& indices)
    {
        if (indices.size() > maximumNamedClusters)
            return {};
        ClusterSelection selected;
        for (const auto index : indices) {
            if (index >= clusters.size())
                return {};
            const auto& cluster = clusters.at(index);
            const auto id = cluster.getId();
            const auto name = cluster.getName().trimmed();
            if (id.isEmpty() || name.isEmpty() || selected.names.contains(id))
                return {};
            selected.names.insert(id, name);
        }
        return selected;
    }
};

} // namespace history
