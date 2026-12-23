// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Piotr Balwierz
//
// The JSON tree viewer.

#pragma once

#include "tui/terminal.hpp"

#if !defined(VV_CORE_LIB) && !defined(VV_NO_TUI)

// A folding tree over a JsonDoc, in jless's "data mode": one row per value,
// keys bare when they are identifiers, array indices shown, a collapsed
// container previewed on its row ({…} 3 keys  {"id": 1, …}), scalars printed
// as written in the file. The cursor and the top of the screen are paths
// (container, child index), so moving costs the same at any file size; only
// the containers on screen are ever indexed. `t` hands over to the table view
// (tui.cpp runs TableTUI in the same session and comes back on its `t`).
class JsonTree {
public:
    enum class Exit { Quit, OpenTable };
    // What `t` asked for: the whole document, or the array of objects at or
    // above the cursor (records nested in the document, e.g. a GeoJSON
    // .features, a notebook's .cells, a HAR's .log.entries).
    struct TableTarget { bool whole = true; vvjson::JNode node; std::string path; };

    virtual ~JsonTree() = default;
    virtual Exit run_in(TuiSession& session) = 0;
    virtual const TableTarget& table_target() const = 0;
    // A message for the status line of the next frame.
    virtual void flash(const std::string& m) = 0;
};

std::unique_ptr<JsonTree> make_json_tree(vvjson::JsonDoc& doc, const std::string& label);

#endif  // !VV_CORE_LIB && !VV_NO_TUI
