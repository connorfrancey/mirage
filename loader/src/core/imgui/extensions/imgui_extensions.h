#pragma once

#include <imgui.h>

namespace mirage::ui::imgui {
    /**
     * @brief Draw alternating backgrounds behind a collection of rows.
     *
     * Uses ImGuiListClipper to draw only visible rows.
     *
     * @param row_count Total number of rows.
     * @param line_height Height of each row.
     * @param x1 Left screen-space coordinate.
     * @param x2 Right screen-space coordinate.
     * @param col_even Background color for even rows.
     * @param col_odd Background color for odd rows.
     */
    void draw_rows_background(
        int row_count,
        float line_height,
        float x1,
        float x2,
        ImU32 col_even,
        ImU32 col_odd
    );
}